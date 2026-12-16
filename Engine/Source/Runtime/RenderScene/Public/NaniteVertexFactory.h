// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "HAL/LowLevelMemTracker.h"
#include "LocalVertexFactory.h"
#include "PrimitiveViewRelevance.h"
#include "RenderingThread.h"
#include "RenderResource.h"
#include "ShaderParameters.h"
#include "VertexFactory.h"

#define UE_API RENDERSCENE_API

LLM_DECLARE_TAG_API(Nanite, UE_API);

// Vertex factory that performs Nanite base pass material shading with
// compute shaders instead of vertex and pixel shaders.
class FNaniteVertexFactory final : public FVertexFactory
{
	DECLARE_VERTEX_FACTORY_TYPE_API(FNaniteVertexFactory, UE_API);

public:
	FNaniteVertexFactory(ERHIFeatureLevel::Type FeatureLevel);
	UE_API ~FNaniteVertexFactory();

	UE_API virtual void InitRHI(FRHICommandListBase& RHICmdList) override final;

	static UE_API bool ShouldCompilePermutation(const FVertexFactoryShaderPermutationParameters& Parameters);
	static UE_API void ModifyCompilationEnvironment(const FVertexFactoryShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);
};

namespace Nanite
{

/** Owns the one Nanite vertex factory, on platforms that support Nanite. */
class FVertexFactoryResource : public FRenderResource
{
public:
	UE_API virtual void InitRHI(FRHICommandListBase& RHICmdList) override;
	UE_API virtual void ReleaseRHI() override;

	FNaniteVertexFactory* GetVertexFactory() { return VertexFactory; }

private:
	FNaniteVertexFactory* VertexFactory = nullptr;
};

extern UE_API TGlobalResource<FVertexFactoryResource> GVertexFactoryResource;

} // namespace Nanite

#undef UE_API
