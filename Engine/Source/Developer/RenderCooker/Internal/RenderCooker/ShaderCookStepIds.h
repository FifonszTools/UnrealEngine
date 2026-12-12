// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MainLoopStep.h"

// The ids of the steps that bring shader compiling to a cook process without Engine (Private/ShaderCookSteps.cpp).
namespace UE::Cook::Steps
{
	using MainLoop::FStepId;

	inline constexpr FStepId ShaderPlatformInfo("ShaderPlatformInfo");
	inline constexpr FStepId ShaderPlatformConfig("ShaderPlatformConfig");
	// /Engine and /Project.
	inline constexpr FStepId ShaderSourceDirectories("ShaderSourceDirectories");
	inline constexpr FStepId ShaderAutogenDirectory("ShaderAutogenDirectory");
	inline constexpr FStepId ShaderCompilerStats("ShaderCompilerStats");
	inline constexpr FStepId ShaderHashCache("ShaderHashCache");
	// The source hashes and uniform buffer includes of the committed shader types.
	inline constexpr FStepId ShaderTypesInit("ShaderTypesInit");
	inline constexpr FStepId ShaderCompileJobManager("ShaderCompileJobManager");
	// Global shaders can compile.
	inline constexpr FStepId ShaderCompiling("ShaderCompiling");
}
