// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Algo/AnyOf.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "Decals/DecalRendering.h"
#include "Decals/DecalRenderingCommon.h"
#include "LocalVertexFactory.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "MaterialShared.h"
#include "MeshMaterialShader.h"
#include "Misc/AutomationTest.h"
#include "RenderUtils.h"
#include "SceneProxies/DecalSceneProxy.h"
#include "RenderSceneUtils.h"
#include "Shader.h"
#include "VertexFactory.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

namespace UE::MeshDecalShaderTests
{
	/** Whether the shader type compiles for the permutation. The decal shader classes are private to their source file, so they are found by name. */
	static bool ShouldCompile(const TCHAR* InShaderTypeName, FMeshMaterialShaderPermutationParameters const& InParameters)
	{
		const FShaderType* ShaderType = FindShaderTypeByName(FHashedName(InShaderTypeName));
		return ShaderType && ShaderType->ShouldCompilePermutation(InParameters);
	}

	/** Names of the mesh material shader types that compile at least one permutation for the material on the vertex factory. */
	static TArray<FString> FindCompiledShaderTypes(
		const EShaderPlatform InPlatform,
		FMaterialShaderParameters const& InMaterialParameters,
		FVertexFactoryType const* InVertexFactoryType,
		const EShaderPermutationFlags InFlags)
	{
		TArray<FString> ShaderTypeNames;
		for (const FShaderType* ShaderType : FShaderType::GetSortedTypes(FShaderType::EShaderTypeForDynamicCast::MeshMaterial))
		{
			if (!InVertexFactoryType->ShouldCache(FVertexFactoryShaderPermutationParameters(InPlatform, InMaterialParameters, InVertexFactoryType, ShaderType, InFlags)))
			{
				continue;
			}

			for (int32 PermutationId = 0; PermutationId < ShaderType->GetPermutationCount(); ++PermutationId)
			{
				if (ShaderType->ShouldCompilePermutation(FMeshMaterialShaderPermutationParameters(InPlatform, InMaterialParameters, InVertexFactoryType, PermutationId, InFlags)))
				{
					ShaderTypeNames.Add(ShaderType->GetName());
					break;
				}
			}
		}
		return ShaderTypeNames;
	}
}

/**
 * Mobile draws projected decals in the mesh decal passes: the projected decal shaders compile for the
 * mobile shader platforms, only for the decal box vertex factory and nothing else compiles for it but the debug view
 * mode shaders, the legacy per-decal shaders are gone, and the mobile mesh decal passes draw the same stages as the
 * former mobile per-decal pass.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMobileProjectedDecalShadersTest, "System.Renderer.Decals.Mobile.ProjectedDecalShaders", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext)
bool FMobileProjectedDecalShadersTest::RunTest(const FString& Parameters)
{
	using namespace UE::MeshDecalShaderTests;

	UMaterial* DecalMaterial = UMaterial::GetDefaultMaterial(MD_DeferredDecal);
	const FMaterialResource* DecalResource = DecalMaterial ? DecalMaterial->GetMaterialResource(GMaxRHIShaderPlatform) : nullptr;
	if (!TestNotNull(TEXT("Default decal material resource"), DecalResource))
	{
		return false;
	}
	const FConservativeShaderParameters MaterialParameters(DecalResource);

	const FVertexFactoryType* BoxVertexFactoryType = FDecalSceneProxy::GetBoxVertexFactoryType();
	if (!TestNotNull(TEXT("Decal box vertex factory type"), BoxVertexFactoryType))
	{
		return false;
	}
	TestTrue(TEXT("The decal box has its own vertex factory type"), BoxVertexFactoryType != &FLocalVertexFactory::StaticType);

	const TCHAR* ProjectedDecalVS = TEXT("FProjectedDecalVS");
	const TCHAR* ProjectedDecalPS = TEXT("FProjectedDecalPS");
	const TCHAR* MeshDecalsVS = TEXT("FMeshDecalsVS");
	const TCHAR* ProjectedDecalShaderTypes[] = { ProjectedDecalVS, ProjectedDecalPS, TEXT("FProjectedDecalEmissivePS"), TEXT("FProjectedDecalAmbientOcclusionPS") };
	// The shader complexity view modes draw the decal box with the debug view mode shaders, on the platforms that compile them.
	const TCHAR* DebugViewModeShaderTypes[] = { TEXT("FDebugViewModeVS"), TEXT("FDebugViewModePS") };
	for (const TCHAR* ShaderTypeName : { ProjectedDecalVS, ProjectedDecalPS, MeshDecalsVS })
	{
		TestNotNull(FString::Printf(TEXT("Shader type %s"), ShaderTypeName), FindShaderTypeByName(FHashedName(ShaderTypeName)));
	}

	const EShaderPlatform MobilePlatforms[] = { SP_VULKAN_ES3_1_ANDROID, SP_OPENGL_ES3_1_ANDROID, SP_METAL_ES3_1_IOS };
	for (const EShaderPlatform Platform : MobilePlatforms)
	{
		if (!FDataDrivenShaderPlatformInfo::IsValid(Platform))
		{
			continue;
		}
		const FString PlatformName = FDataDrivenShaderPlatformInfo::GetName(Platform).ToString();
		const FMeshMaterialShaderPermutationParameters BoxVF(Platform, MaterialParameters, BoxVertexFactoryType, 0, EShaderPermutationFlags::None);
		TestTrue(FString::Printf(TEXT("%s: projected decal VS compiles"), *PlatformName), ShouldCompile(ProjectedDecalVS, BoxVF));
		TestTrue(FString::Printf(TEXT("%s: projected decal PS compiles"), *PlatformName), ShouldCompile(ProjectedDecalPS, BoxVF));
		TestFalse(FString::Printf(TEXT("%s: the decal box vertex factory does not compile for the mesh decal VS"), *PlatformName),
			BoxVertexFactoryType->ShouldCache(FVertexFactoryShaderPermutationParameters(Platform, MaterialParameters, BoxVertexFactoryType, FindShaderTypeByName(FHashedName(MeshDecalsVS)), EShaderPermutationFlags::None)));
		TestEqual(FString::Printf(TEXT("%s: base stage of the default decal material"), *PlatformName),
			int32(DecalRendering::GetBaseRenderStage(DecalRendering::ComputeDecalBlendDesc(Platform, MaterialParameters))),
			int32(IsUsingDBuffers(Platform) ? EDecalRenderStage::BeforeBasePass : (IsMobileDeferredShadingEnabled(Platform) ? EDecalRenderStage::MobileBeforeLighting : EDecalRenderStage::Mobile)));

		const FMeshMaterialShaderPermutationParameters LocalVF(Platform, MaterialParameters, &FLocalVertexFactory::StaticType, 0, EShaderPermutationFlags::None);
		TestFalse(FString::Printf(TEXT("%s: only the decal box vertex factory"), *PlatformName), ShouldCompile(ProjectedDecalVS, LocalVF));
		TestTrue(FString::Printf(TEXT("%s: mesh decal VS accepts the local vertex factory"), *PlatformName), ShouldCompile(MeshDecalsVS, LocalVF));
	}

	// The decal box vertex factory compiles for decal materials whatever their mesh usage, and only for the shader types
	// registered with it: the projected decal ones and the debug view mode ones. Anything else would add shaders to every
	// decal material.
	FMaterialShaderParameters NoMeshUsageParameters = MaterialParameters;
	NoMeshUsageParameters.bIsUsedWithStaticMesh = 0;
	NoMeshUsageParameters.bIsUsedWithInstancedStaticMeshes = 0;
	NoMeshUsageParameters.bIsUsedWithSkeletalMesh = 0;
	NoMeshUsageParameters.bIsUsedWithInstancedSkinnedMesh = 0;
	NoMeshUsageParameters.bIsUsedWithMeshDeformer = 0;
	FMaterialShaderParameters StaticMeshUsageParameters = NoMeshUsageParameters;
	StaticMeshUsageParameters.bIsUsedWithStaticMesh = 1;

	TArray<EShaderPlatform, TInlineAllocator<4>> BoxPlatforms;
	BoxPlatforms.Add(GMaxRHIShaderPlatform);
	for (const EShaderPlatform Platform : MobilePlatforms)
	{
		if (FDataDrivenShaderPlatformInfo::IsValid(Platform))
		{
			BoxPlatforms.AddUnique(Platform);
		}
	}

	for (const EShaderPlatform Platform : BoxPlatforms)
	{
		const FString PlatformName = FDataDrivenShaderPlatformInfo::GetName(Platform).ToString();
		TestTrue(FString::Printf(TEXT("%s: the local vertex factory compiles for the mesh decal VS with static mesh usage"), *PlatformName),
			FLocalVertexFactory::StaticType.ShouldCache(FVertexFactoryShaderPermutationParameters(Platform, StaticMeshUsageParameters, &FLocalVertexFactory::StaticType, FindShaderTypeByName(FHashedName(MeshDecalsVS)), EShaderPermutationFlags::None)));

		for (FMaterialShaderParameters const* UsageParameters : { &NoMeshUsageParameters, &StaticMeshUsageParameters })
		{
			const TCHAR* UsageName = UsageParameters == &NoMeshUsageParameters ? TEXT("no mesh usage") : TEXT("static mesh usage");
			for (const TCHAR* ShaderTypeName : ProjectedDecalShaderTypes)
			{
				TestTrue(FString::Printf(TEXT("%s, %s: the decal box vertex factory compiles for %s"), *PlatformName, UsageName, ShaderTypeName),
					BoxVertexFactoryType->ShouldCache(FVertexFactoryShaderPermutationParameters(Platform, *UsageParameters, BoxVertexFactoryType, FindShaderTypeByName(FHashedName(ShaderTypeName)), EShaderPermutationFlags::None)));
			}

			for (const EShaderPermutationFlags Flags : { EShaderPermutationFlags::None, EShaderPermutationFlags::HasEditorOnlyData })
			{
				for (FString const& ShaderTypeName : FindCompiledShaderTypes(Platform, *UsageParameters, BoxVertexFactoryType, Flags))
				{
					const auto MatchesName = [&ShaderTypeName](const TCHAR* InExpectedName) { return ShaderTypeName == InExpectedName; };
					const bool bExpected = Algo::AnyOf(ProjectedDecalShaderTypes, MatchesName) || Algo::AnyOf(DebugViewModeShaderTypes, MatchesName);
					TestTrue(FString::Printf(TEXT("%s, %s, flags %u: %s is a decal box shader type"), *PlatformName, UsageName, uint32(Flags), *ShaderTypeName), bExpected);
				}
			}
		}
	}

	// Other material domains never compile for the decal box vertex factory.
	const UMaterial* SurfaceMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
	const FMaterialResource* SurfaceResource = SurfaceMaterial ? SurfaceMaterial->GetMaterialResource(GMaxRHIShaderPlatform) : nullptr;
	if (TestNotNull(TEXT("Default surface material resource"), SurfaceResource))
	{
		TestFalse(TEXT("Surface materials do not compile for the decal box vertex factory"),
			BoxVertexFactoryType->ShouldCache(FVertexFactoryShaderPermutationParameters(GMaxRHIShaderPlatform, FConservativeShaderParameters(SurfaceResource), BoxVertexFactoryType, FindShaderTypeByName(FHashedName(ProjectedDecalVS)), EShaderPermutationFlags::None)));
	}

	// The former mobile per-decal shaders are removed.
	for (const TCHAR* LegacyShader : { TEXT("FDeferredDecalVS"), TEXT("FDeferredDecalPS"), TEXT("FDeferredDecalEmissivePS"), TEXT("FDeferredDecalAmbientOcclusionPS"), TEXT("FDeferredDecalMobilePS") })
	{
		TestNull(FString::Printf(TEXT("Legacy shader type %s"), LegacyShader), FindShaderTypeByName(FHashedName(LegacyShader)));
	}

	// Mesh decal pass stages: deferred unchanged, mobile as the former per-decal pass (emissive stage on DBuffer platforms).
	TestEqual(TEXT("Deferred scene color pass"), int32(GetMeshDecalPassRenderStage(ERHIFeatureLevel::SM5, EDecalRenderTargetMode::SceneColor, EShadingPath::Deferred)), int32(EDecalRenderStage::Emissive));
	TestEqual(TEXT("Deferred GBuffer pass"), int32(GetMeshDecalPassRenderStage(ERHIFeatureLevel::SM5, EDecalRenderTargetMode::SceneColorAndGBuffer, EShadingPath::Deferred)), int32(EDecalRenderStage::BeforeLighting));
	TestEqual(TEXT("Mobile GBuffer pass"), int32(GetMeshDecalPassRenderStage(ERHIFeatureLevel::ES3_1, EDecalRenderTargetMode::SceneColorAndGBuffer, EShadingPath::Mobile)), int32(EDecalRenderStage::MobileBeforeLighting));
	TestEqual(TEXT("Mobile DBuffer pass"), int32(GetMeshDecalPassRenderStage(ERHIFeatureLevel::ES3_1, EDecalRenderTargetMode::DBuffer, EShadingPath::Mobile)), int32(EDecalRenderStage::BeforeBasePass));
	const bool bMobileDBuffer = IsUsingDBuffers(GetFeatureLevelShaderPlatform(ERHIFeatureLevel::ES3_1));
	TestEqual(TEXT("Mobile scene color pass"), int32(GetMeshDecalPassRenderStage(ERHIFeatureLevel::ES3_1, EDecalRenderTargetMode::SceneColor, EShadingPath::Mobile)),
		int32(bMobileDBuffer ? EDecalRenderStage::Emissive : EDecalRenderStage::Mobile));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING
