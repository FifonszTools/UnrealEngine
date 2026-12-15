// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Math/IntPoint.h"
#include "Misc/App.h"
#include "PixelFormat.h"
#include "Templates/Function.h"

class FRHICommandListImmediate;

namespace UE::MainLoop
{

// Published under Steps::WindowSettings, before the PlatformApplication step, to change the window.
struct FWindowSettings
{
	FString Title = FApp::GetProjectName();
	// Client size. Follows the window when the user resizes it.
	FIntPoint Size = { 1280, 720 };
	EPixelFormat PixelFormat = PF_B8G8R8A8;
	bool bLockToVsync = false;
	// Draws into the viewport, called on the rendering thread inside its render pass. Needs MainLoopShaderSteps.inl.
	TFunction<void(FRHICommandListImmediate&, FIntPoint ViewportSize)> Draw;
};

// The client size the window is made at: what Settings ask for, or the whole display when the platform's display decides it
// (no windowed mode, or a host such as a browser page that sizes the window).
inline FIntPoint GetWindowSize(const FWindowSettings& Settings, const FIntPoint& DisplaySize, bool bDisplayDecidesSize)
{
	return bDisplayDecidesSize ? DisplaySize : Settings.Size;
}

}
