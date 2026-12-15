// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Math/IntPoint.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "VirtualTextureVisualization.generated.h"

class FRDGBuilder;
class FViewInfo;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of VirtualTexture.Debug. */
USTRUCT(meta = (PythonType))
struct FVirtualTextureDebugResponseData
{
	GENERATED_BODY()

	/** The size of the view rect. Its width is the row stride of the Debug buffer. */
	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint ViewSize = FIntPoint::ZeroValue;

	/** The origin of the view rect in the scene textures, which the debug materials index the Debug buffer with. */
	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint ViewRectMin = FIntPoint::ZeroValue;
};

namespace VirtualTexture
{
	/** Written by the debug materials into the extended debug area of the virtual texture feedback buffer. */
	inline const FLazyName DebugEndpoint(TEXT("VirtualTexture.Debug"));

	/** The output of VirtualTexture.Debug. */
	inline const FLazyName DebugEndpointOutput(TEXT("Debug"));

	/** Answers the views' requests for VirtualTexture.Debug. Call once the frame's feedback is written, before EndFeedback. */
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, TConstArrayView<FViewInfo> Views);
}

/**
 * The virtual texture view mode of FRenderTargetViewModeCompositor: translates the VisualizeVirtualTexture show flag to requests
 * for VirtualTexture.Debug, and draws its counts in color over the desaturated scene, with a legend.
 */
namespace VirtualTexture::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();
}
