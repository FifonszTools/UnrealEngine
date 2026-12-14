// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "MainLoopStep.h"

#define UE_API ENGINERUNTIME_API

namespace UE::EngineRuntime
{

/**
 * Loads the cooked global shader map and frees it on exit, as Steps::GlobalShaders. A host without Engine adds these
 * with MainLoop's GetShaderSteps() and GetRenderSteps(), and requires them; the cook adds only the shader steps.
 */
UE_API TConstArrayView<MainLoop::FStep> GetGlobalShaderSteps();

} // namespace UE::EngineRuntime

#undef UE_API
