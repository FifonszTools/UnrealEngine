// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CanvasTypes.h"
#include "RenderGraphBuilder.h"
#include "SceneView.h"
#include "ScreenPass.h"

/** Calls Function with a canvas that draws over Output, then adds the pass that renders what Function drew. */
template <typename TFunction>
inline void AddDrawCanvasPass(
	FRDGBuilder& GraphBuilder,
	FRDGEventName&& PassName,
	const FSceneView& View,
	FScreenPassRenderTarget Output,
	TFunction Function)
{
	checkf(Output.IsValid(), TEXT("AddDrawCanvasPass needs a valid output texture."));

	const FSceneViewFamily& ViewFamily = *View.Family;
	FCanvas& Canvas = *FCanvas::Create(GraphBuilder, Output.Texture, nullptr, ViewFamily.Time, View.GetShaderPlatform(), ViewFamily.DebugDPIScale);
	Canvas.SetRenderTargetRect(Output.ViewRect);

	Function(Canvas);

	const bool bFlush = false;
	Canvas.Flush_RenderThread(GraphBuilder, bFlush);
}
