// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "DataDrivenShaderPlatformInfo.h"
#include "DepthRendering.h"
#include "LocalVertexFactory.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialRenderProxy.h"
#include "MaterialShared.h"
#include "MeshBatch.h"
#include "MeshMaterialShader.h"
#include "MeshPassProcessor.h"
#include "Misc/AutomationTest.h"
#include "PrimitiveUniformShaderParameters.h"
#include "RenderingThread.h"
#include "RenderUtils.h"
#include "SkinnedGeometryVertexFactory.h"
#include "StaticMeshVertexBuffers.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLocalVertexFactoryBindingsTest,
	"System.Renderer.SkinnedGeometry.LocalVertexFactoryBindings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

/**
 * A local vertex factory binds a GPU skin pass-through factory's override streams and loose parameters through its
 * virtual hooks, and none for a plain one. The loose parameters keep the shader name the vertex factory shader binds.
 */
bool FLocalVertexFactoryBindingsTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("the skinned loose parameters keep their shader name"),
		FString(FSkinnedGeometryVertexFactoryLooseParameters::FTypeInfo::GetStructMetadata()->GetShaderVariableName()), FString(TEXT("SkinnedGeometryVFLooseParameters")));

	if (GUsingNullRHI)
	{
		AddInfo(TEXT("The binding checks need a real RHI."));
		return true;
	}

	const ERHIFeatureLevel::Type FeatureLevel = GMaxRHIFeatureLevel;
	constexpr uint32 NumVertices = 4;
	// As CreateForSkinningCache picks the fetch: from the feature level's platform, falling back to shader resource fetch
	// when the mesh's typed views would exceed the typed view limit.
	const FSkinnedGeometryVertexFactory::EVertexFetch VertexFetch = FSkinnedGeometryVertexFactory::GetSkinningCacheVertexFetch(GetFeatureLevelShaderPlatform(FeatureLevel));
	const bool bMeshViewsFallBack = VertexFetch == FSkinnedGeometryVertexFactory::EVertexFetch::MeshViews && uint64(NumVertices) * 3 > UE::SkinningCache::GetMaxTypedViewElements();
	const bool bExpectPassThrough = VertexFetch != FSkinnedGeometryVertexFactory::EVertexFetch::ShaderResource && !bMeshViewsFallBack;
	const FMaterialRenderProxy* MaterialProxy = UMaterial::GetDefaultMaterial(MD_Surface)->GetRenderProxy();

	struct FResult
	{
		int32 PlainOverrideStreams = INDEX_NONE;
		bool bPlainHasLooseParameters = true;
		bool bIsPassThrough = false;
		int32 PassThroughOverrideStreams = INDEX_NONE;
		bool bLooseParametersMatch = false;
		bool bFoundShader = false;
		int32 PassThroughBoundStreams = INDEX_NONE;
		bool bBoundStreamsAreOverrideStreams = false;
		int32 PlainBoundStreams = INDEX_NONE;
	} Result;

	ENQUEUE_RENDER_COMMAND(LocalVertexFactoryBindingsTest)([&Result, FeatureLevel, MaterialProxy](FRHICommandListImmediate& RHICmdList)
	{
		FLocalVertexFactory PlainVertexFactory(FeatureLevel, "LocalVertexFactoryBindingsTest.Plain");
		FStaticMeshVertexBuffers VertexBuffers;
		InitWithDummyData(VertexBuffers, RHICmdList, &PlainVertexFactory, NumVertices);

		TUniquePtr<FSkinnedGeometryVertexFactory> SkinnedVertexFactory = FSkinnedGeometryVertexFactory::CreateForSkinningCache(
			RHICmdList, FeatureLevel, "LocalVertexFactoryBindingsTest.Skinned", VertexBuffers, nullptr, /*bIsInstanced=*/ false);

		// The hooks, called through the base class as the shader bindings do.
		const FLocalVertexFactory& Plain = PlainVertexFactory;
		const FLocalVertexFactory& Skinned = *SkinnedVertexFactory;
		FVertexInputStreamArray PlainStreams;
		Plain.GetOverrideVertexStreams(PlainStreams);
		Result.PlainOverrideStreams = PlainStreams.Num();
		Result.bPlainHasLooseParameters = Plain.GetLooseParametersUniformBuffer() != nullptr;
		Result.bIsPassThrough = Skinned.IsGPUSkinPassThrough();
		FVertexInputStreamArray SkinnedStreams;
		Skinned.GetOverrideVertexStreams(SkinnedStreams);
		Result.PassThroughOverrideStreams = SkinnedStreams.Num();
		Result.bLooseParametersMatch = Skinned.GetLooseParametersUniformBuffer() == SkinnedVertexFactory->LooseParametersUniformBuffer.GetReference();

		// The local vertex factory's shader bindings, with a real depth-only vertex shader of the default material.
		const FMaterial* Material = MaterialProxy->GetMaterialNoFallback(FeatureLevel);
		// Fetched as the depth pass does: the shader may exist only inside a depth shader pipeline.
		TShaderRef<TDepthOnlyVS<false>> VertexShader;
		TShaderRef<FDepthOnlyPS> PixelShader;
		FShaderPipelineRef ShaderPipeline;
		Result.bFoundShader = Material && GetDepthPassShaders<false>(*Material, &FLocalVertexFactory::StaticType, FeatureLevel, /*bMaterialUsesPixelDepthOffset=*/ false, VertexShader, PixelShader, ShaderPipeline)
			&& VertexShader.IsValid();
		if (VertexShader.IsValid())
		{
			auto BindStreams = [&VertexShader, FeatureLevel](const FLocalVertexFactory& VertexFactory)
			{
				FMeshBatch MeshBatch;
				MeshBatch.VertexFactory = &VertexFactory;
				// Bound only when the factory doesn't support GPU Scene; without one the bindings fail a check.
				MeshBatch.Elements[0].PrimitiveUniformBufferResource = &GIdentityPrimitiveUniformBuffer;
				FMeshDrawShaderBindings ShaderBindings;
				ShaderBindings.Initialize(VertexShader);
				FMeshDrawSingleShaderBindings SingleShaderBindings = ShaderBindings.GetSingleShaderBindings(SF_Vertex);
				FVertexInputStreamArray VertexStreams;
				VertexShader->GetElementShaderBindings(VertexShader.GetPointerTable(), nullptr, nullptr, &VertexFactory, EVertexInputStreamType::Default, FeatureLevel,
					nullptr, MeshBatch, MeshBatch.Elements[0], FMeshMaterialShaderElementDataBase(), SingleShaderBindings, VertexStreams);
				return VertexStreams;
			};
			const FVertexInputStreamArray PassThroughBoundStreams = BindStreams(Skinned);
			Result.PassThroughBoundStreams = PassThroughBoundStreams.Num();
			Result.bBoundStreamsAreOverrideStreams = PassThroughBoundStreams == SkinnedStreams;
			Result.PlainBoundStreams = BindStreams(Plain).Num();
		}

		SkinnedVertexFactory->ReleaseResource();
		PlainVertexFactory.ReleaseResource();
		VertexBuffers.PositionVertexBuffer.ReleaseResource();
		VertexBuffers.StaticMeshVertexBuffer.ReleaseResource();
		VertexBuffers.ColorVertexBuffer.ReleaseResource();
	});
	FlushRenderingCommands();

	UE_LOGF(LogTemp, Display, "LocalVertexFactoryBindings: GPU skin pass-through: %d, override streams: %d, bound streams: %d", int32(Result.bIsPassThrough), Result.PassThroughOverrideStreams, Result.PassThroughBoundStreams);
	TestEqual(TEXT("a plain local vertex factory has no override streams"), Result.PlainOverrideStreams, 0);
	TestFalse(TEXT("a plain local vertex factory has no loose parameters"), Result.bPlainHasLooseParameters);
	TestEqual(TEXT("a skinning cache factory is a GPU skin pass-through factory where the platform binds its entry as streams or views"), Result.bIsPassThrough, bExpectPassThrough);
	TestTrue(TEXT("the loose parameters hook returns the skinned factory's buffer"), Result.bLooseParametersMatch);
	if (Result.bIsPassThrough)
	{
		TestTrue(TEXT("a pass-through factory has override streams"), Result.PassThroughOverrideStreams > 0);
	}
	if (TestTrue(TEXT("the default material has a depth-only vertex shader for the local vertex factory"), Result.bFoundShader))
	{
		TestEqual(TEXT("the bindings add the pass-through factory's override streams"), Result.PassThroughBoundStreams, Result.bIsPassThrough ? Result.PassThroughOverrideStreams : 0);
		if (Result.bIsPassThrough)
		{
			TestTrue(TEXT("the bound streams are the override streams the hook returns, in order"), Result.bBoundStreamsAreOverrideStreams);
		}
		TestEqual(TEXT("the bindings add no streams for a plain factory"), Result.PlainBoundStreams, 0);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
