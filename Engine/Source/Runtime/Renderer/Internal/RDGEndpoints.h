// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/StringView.h"
#include "Math/IntRect.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "RDGEndpoints.generated.h"

/**
 * The resources passes of the render graph write, as private endpoints (ERenderEndpointAccess::Private): for renderer
 * debugging tools, such as VisualizeTexture. Their names and contents change with any change to the renderer, so code outside the
 * renderer must not depend on them.
 *
 * Each named resource is an endpoint: RDG.Texture.<Name> and RDG.Buffer.<Name>. Resources are offered for all views, the
 * first time a pass writes them. Requests must accept private endpoints, see FRequest::AcceptedAccess. An unversioned request
 * gets the resource as the render left it. Outputs are copies.
 *
 * Texture endpoints: output Texture, a 2D subresource of the resource, see FRDGResourceEndpointParameters. Volume textures
 * aren't supported. Non-multisampled 2D depth stencil textures also have output Stencil, the stencil plane as R8_UINT, since
 * the depth copy is R32F. Data: FRDGTextureEndpointData.
 * Buffer endpoints: output Buffer. Data: FRDGBufferEndpointData.
 */
namespace UE::Renderer::RDGEndpoints
{
	inline constexpr FStringView TexturePrefix = TEXTVIEW("RDG.Texture.");
	inline constexpr FStringView BufferPrefix = TEXTVIEW("RDG.Buffer.");

	RENDERER_API FName GetTextureEndpoint(FStringView ResourceName);
	RENDERER_API FName GetBufferEndpoint(FStringView ResourceName);
}

/** FRequest::Parameters of the RDG.Texture.* and RDG.Buffer.* endpoints. */
USTRUCT(meta = (PythonType))
struct FRDGResourceEndpointParameters
{
	GENERATED_BODY()

	/**
	 * Which write of the resource to respond with: the resource right after the Version-th pass that wrote it this render, starting at 0.
	 * INDEX_NONE is the resource as the render left it.
	 */
	UPROPERTY(meta = (PythonReadWrite))
	int32 Version = INDEX_NONE;

	/** Textures: the mip to respond with. */
	UPROPERTY(meta = (PythonReadWrite))
	int32 MipIndex = 0;

	/** Textures: the array slice to respond with, or for cubes, the face (ArraySlice * 6 + Face). */
	UPROPERTY(meta = (PythonReadWrite))
	int32 Slice = 0;
};

/** FResponse::Data of the RDG.Texture.* endpoints. */
USTRUCT(meta = (PythonType))
struct FRDGTextureEndpointData
{
	GENERATED_BODY()

	/** The write responded with. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 Version = 0;

	/** How many times passes wrote the resource this render, so far. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 VersionCount = 0;

	/** The description of the resource, see FRDGTextureDesc. */
	UPROPERTY(meta = (PythonReadOnly))
	FString DescriptionInfo;

	/** EPixelFormat of the resource. Depth stencil formats are copied to PF_R32_FLOAT. */
	UPROPERTY(meta = (PythonReadOnly))
	uint8 Format = 0;

	UPROPERTY(meta = (PythonReadOnly))
	bool bDepthStencil = false;

	/** The region of mip 0 that holds the render's views; scene textures are shared by renders, and padded. */
	UPROPERTY(meta = (PythonReadOnly))
	FIntPoint VisualizeExtent = FIntPoint::ZeroValue;

	/** The view rects of the render. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FIntRect> ViewRects;
};

/** FResponse::Data of the RDG.Buffer.* endpoints. */
USTRUCT(meta = (PythonType))
struct FRDGBufferEndpointData
{
	GENERATED_BODY()

	/** The write responded with. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 Version = 0;

	/** How many times passes wrote the resource this render, so far. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 VersionCount = 0;
};
