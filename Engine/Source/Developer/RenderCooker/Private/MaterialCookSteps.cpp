// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Brings what material loads need to a cook process that links RenderCooker without Engine (Engine has its own).

#if !WITH_ENGINE && WITH_EDITOR

#include "MainLoop.h"
#include "MainLoopContext.h"
#include "MainLoopStepIds.h"
#include "Materials/IMaterialBuildEngineHost.h"

namespace UE::Cook
{

// Saved texture expressions only write a texture that differs from the engine's default, so they load and save as with Engine
// only once the default is loaded. The class default objects are built by then, and the host gives them the texture too.
static MainLoop::FAutoStep GLoadExpressionDefaultTextures({
	.Id = "RenderCooker.ExpressionDefaultTextures",
	.Function = [](MainLoop::FContext&) { MaterialBuild::GetEngineHost().LoadMaterialExpressionDefaultTextures(); },
	.Requires = { MainLoop::Steps::CoreUObject },
	.After = { MainLoop::Steps::UObjectRegistration, MainLoop::Steps::PluginsConfigure, MainLoop::Steps::ConsoleVariables },
}, nullptr);

} // namespace UE::Cook

#endif // !WITH_ENGINE && WITH_EDITOR
