// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NaniteVertexFactory.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "HAL/LowLevelMemStats.h"
#include "MaterialShared.h"
#include "MeshMaterialShader.h"
#include "NaniteMaterialSupport.h"
#include "RenderUtils.h"
#include "ShaderCompilerCore.h"

DECLARE_LLM_MEMORY_STAT(TEXT("Nanite"), STAT_NaniteLLM, STATGROUP_LLMFULL);
DECLARE_LLM_MEMORY_STAT(TEXT("Nanite"), STAT_NaniteSummaryLLM, STATGROUP_LLM);
LLM_DEFINE_TAG(Nanite, NAME_None, NAME_None, GET_STATFNAME(STAT_NaniteLLM), GET_STATFNAME(STAT_NaniteSummaryLLM));

FNaniteVertexFactory::FNaniteVertexFactory(ERHIFeatureLevel::Type FeatureLevel) : ::FVertexFactory(FeatureLevel)
{
	// We do not want a vertex declaration since this factory is pure compute
	bNeedsDeclaration = false;
}

FNaniteVertexFactory::~FNaniteVertexFactory()
{
	ReleaseResource();
}

void FNaniteVertexFactory::InitRHI(FRHICommandListBase& RHICmdList)
{
	LLM_SCOPE_BYTAG(Nanite);
}

bool FNaniteVertexFactory::ShouldCompilePermutation(const FVertexFactoryShaderPermutationParameters& Parameters)
{
	const bool bRayTracingHitGroup = Parameters.ShaderType->GetFrequency() == SF_RayHitGroup && FDataDrivenShaderPlatformInfo::GetSupportsNaniteRayTracing(Parameters.Platform);

	bool bShouldCompile =
		(Parameters.ShaderType->GetFrequency() == SF_Compute || bRayTracingHitGroup) &&
		(Parameters.MaterialParameters.bIsUsedWithNanite || Parameters.MaterialParameters.bIsSpecialEngineMaterial) &&
		Nanite::IsSupportedMaterialDomain(Parameters.MaterialParameters.MaterialDomain) &&
		Nanite::IsSupportedBlendMode(Parameters.MaterialParameters) &&
		DoesPlatformSupportNanite(Parameters.Platform);

	return bShouldCompile;
}

void FNaniteVertexFactory::ModifyCompilationEnvironment(const FVertexFactoryShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
{
	FVertexFactory::ModifyCompilationEnvironment(Parameters, OutEnvironment);

	const bool bIsRayTracingHitGroup = Parameters.ShaderType->GetFrequency() == SF_RayHitGroup;
	const bool bUseNaniteUniformBuffers = !bIsRayTracingHitGroup;

	OutEnvironment.SetDefine(TEXT("IS_NANITE_SHADING_PASS"), 1);
	OutEnvironment.SetDefine(TEXT("IS_NANITE_PASS"), 1);
	OutEnvironment.SetDefine(TEXT("USE_ANALYTIC_DERIVATIVES"), 1);
	OutEnvironment.SetDefine(TEXT("VF_SUPPORTS_PRIMITIVE_SCENE_DATA"), 1);
	OutEnvironment.SetDefine(TEXT("NANITE_USE_RASTER_UNIFORM_BUFFER"), bUseNaniteUniformBuffers);
	OutEnvironment.SetDefine(TEXT("NANITE_USE_SHADING_UNIFORM_BUFFER"), bUseNaniteUniformBuffers);
	OutEnvironment.SetDefine(TEXT("NANITE_USE_RAYTRACING_UNIFORM_BUFFER"), !bUseNaniteUniformBuffers);
	OutEnvironment.SetDefine(TEXT("NANITE_USE_VIEW_UNIFORM_BUFFER"), 1);
	OutEnvironment.SetDefine(TEXT("NANITE_COMPUTE_SHADE"), 1);
	OutEnvironment.SetDefine(TEXT("ALWAYS_EVALUATE_WORLD_POSITION_OFFSET"),
		Parameters.MaterialParameters.bAlwaysEvaluateWorldPositionOffset ? 1 : 0);

	const bool bBasepass = FCString::Stristr(Parameters.ShaderType->GetShaderFilename(), TEXT("BasePass")) != nullptr; // TODO: Only basepass for now
	const bool bBindless = UseNaniteBindlessShading(Parameters.Platform) && bBasepass;
	OutEnvironment.SetDefine(TEXT("SUPPORTS_BINDLESS_UNIFORM_BUFFER"), bBindless);

	if (NaniteSplineMeshesSupported())
	{
		if (Parameters.MaterialParameters.bIsUsedWithSplineMeshes || Parameters.MaterialParameters.bIsDefaultMaterial)
		{
			// NOTE: This effectively means the logic to deform vertices will be added to the barycentrics calculation in the
			// Nanite shading CS, but will be branched over on instances that do not supply spline mesh parameters. If that
			// frequently causes occupancy issues, we may want to consider ways to split the spline meshes into their own
			// shading bin and permute the CS.
			OutEnvironment.SetDefine(TEXT("USE_SPLINEDEFORM"), 1);
			OutEnvironment.SetDefine(TEXT("USE_SPLINE_MESH_SCENE_RESOURCES"), UseSplineMeshSceneResources(Parameters.Platform));
		}
	}

	const bool bNeedsAssemblyTransforms = NaniteAssembliesSupported() && (Parameters.MaterialParameters.bIsUsedWithNaniteAssemblies || Parameters.MaterialParameters.bIsDefaultMaterial);
	OutEnvironment.SetDefine(TEXT("NANITE_USE_ASSEMBLY_TRANSFORMS"), bNeedsAssemblyTransforms ? 1 : 0);

	if (NaniteSkinnedMeshesSupported())
	{
		if (Parameters.MaterialParameters.bIsUsedWithSkeletalMesh || Parameters.MaterialParameters.bIsDefaultMaterial)
		{
			OutEnvironment.SetDefine(TEXT("USE_SKINNING"), 1);
		}
	}

	// Nanite cloth is evaluated after skinning, for materials used with clothing; it is enabled per mesh section at runtime
	OutEnvironment.SetDefine(TEXT("USE_NANITE_CLOTH"), NaniteSkinnedMeshesSupported() &&
		(Parameters.MaterialParameters.bIsUsedWithSkeletalMesh || Parameters.MaterialParameters.bIsDefaultMaterial) &&
		(Parameters.MaterialParameters.bIsUsedWithAPEXCloth || Parameters.MaterialParameters.bIsDefaultMaterial) ? 1 : 0);

	OutEnvironment.SetDefine(TEXT("NANITE_RAY_TRACING"), bIsRayTracingHitGroup);

	OutEnvironment.CompilerFlags.Add(CFLAG_ForceDXC);
	OutEnvironment.CompilerFlags.Add(CFLAG_HLSL2021);
	OutEnvironment.CompilerFlags.Add(CFLAG_Wave32);
	OutEnvironment.CompilerFlags.Add(CFLAG_RootConstants);
	OutEnvironment.CompilerFlags.Add(CFLAG_ShaderBundle);
	OutEnvironment.CompilerFlags.Add(CFLAG_CheckForDerivativeOps);
	OutEnvironment.CompilerFlags.Add(CFLAG_SupportsMinimalBindless);
}

IMPLEMENT_VERTEX_FACTORY_TYPE(FNaniteVertexFactory, "/Engine/Private/Nanite/NaniteVertexFactory.ush",
	  EVertexFactoryFlags::UsedWithMaterials
	| EVertexFactoryFlags::SupportsStaticLighting
	| EVertexFactoryFlags::SupportsGPUScene
	| EVertexFactoryFlags::SupportsNaniteRendering
	| EVertexFactoryFlags::SupportsComputeShading
	| EVertexFactoryFlags::SupportsManualVertexFetch
	| EVertexFactoryFlags::SupportsRayTracing
	| EVertexFactoryFlags::SupportsLumenMeshCards
	| EVertexFactoryFlags::SupportsLandscape
	| EVertexFactoryFlags::SupportsPSOPrecaching
);

namespace Nanite
{

void FVertexFactoryResource::InitRHI(FRHICommandListBase& RHICmdList)
{
	if (DoesPlatformSupportNanite(GMaxRHIShaderPlatform))
	{
		LLM_SCOPE_BYTAG(Nanite);
		VertexFactory = new FNaniteVertexFactory(GMaxRHIFeatureLevel);
		VertexFactory->InitResource(RHICmdList);
	}
}

void FVertexFactoryResource::ReleaseRHI()
{
	if (DoesPlatformSupportNanite(GMaxRHIShaderPlatform))
	{
		LLM_SCOPE_BYTAG(Nanite);
		delete VertexFactory;
		VertexFactory = nullptr;
	}
}

TGlobalResource<FVertexFactoryResource> GVertexFactoryResource;

} // namespace Nanite
