// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Shaders: the shader types of the linked modules and the cooked shader code libraries. With EngineRuntime's
// registered Steps::GlobalShaders, which loads the cooked global shader map, a render command finds its shaders with
// TShaderMapRef. Nothing is compiled.
//
// Included after MainLoopRenderSteps.inl by the main cpp of a host whose module also depends on RenderCore. The
// host adds GetShaderSteps() together with GetRenderSteps(), links EngineRuntime, whose step joins on its own, and
// requires Steps::GlobalShaders.

#pragma once

#include "GlobalShader.h"
#include "MainLoop.h"
#include "MainLoopStepIds.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "RenderUtils.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "Shader.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCore.h"
#include "ShaderParameterMacros.h"
#include "ShaderParameterMetadata.h"

namespace UE::MainLoop
{

static void CommitShaderParametersMetadataStep(FContext&)
{
	FShaderParametersMetadataRegistration::CommitAll();
}

static void CommitShaderTypesStep(FContext&)
{
	FShaderTypeRegistration::CommitAll();
}

static void InitUniformBufferStructsStep(FContext&)
{
	FShaderParametersMetadata::InitializeAllUniformBufferStructs();
}

static void InitRenderUtilsStep(FContext&)
{
	RenderUtilsInit();
}

// The global library, then the project's, which holds the shaders of its cooked materials. A project that cooks no
// materials has no library of its own, and opening it then does nothing. Neither opens when the code library is off.
static void InitShaderCodeLibraryStep(FContext&)
{
	FShaderCodeLibrary::InitForRuntime(GMaxRHIShaderPlatform);
	FShaderCodeLibrary::OpenLibrary(FApp::GetProjectName(), FPaths::ProjectContentDir());
}

static void ExitShaderCodeLibraryStep(FContext&)
{
	FShaderCodeLibrary::Shutdown();
}

// The shader types commit before the RHI starts. On exit the code library closes before the RHI goes, after the global
// shaders release theirs.
static const FStep GShaderSteps[] =
{
	{ .Id = Steps::ShaderParametersMetadata, .Function = CommitShaderParametersMetadataStep, .Before = { Steps::DynamicRHI } },
	{ .Id = Steps::ShaderTypes, .Function = CommitShaderTypesStep, .After = { Steps::ShaderParametersMetadata }, .Before = { Steps::DynamicRHI } },
	{ .Id = Steps::UniformBufferStructs, .Function = InitUniformBufferStructsStep, .Requires = { Steps::ShaderParametersMetadata }, .After = { Steps::ShaderTypes }, .Before = { Steps::DynamicRHI } },
	{ .Id = Steps::RenderUtils, .Function = InitRenderUtilsStep, .Requires = { Steps::PipelineStateCache } },
	{ .Id = Steps::ShaderCodeLibrary, .Function = InitShaderCodeLibraryStep, .Requires = { Steps::DynamicRHI }, .After = { Steps::RenderUtils } },

	{ .Id = Steps::ShaderCodeLibrary, .Phase = EPhase::Exit, .Function = ExitShaderCodeLibraryStep, .Before = { Steps::DynamicRHI, Steps::IoDispatcher } },
};

static TConstArrayView<FStep> GetShaderSteps()
{
	return GShaderSteps;
}

} // namespace UE::MainLoop
