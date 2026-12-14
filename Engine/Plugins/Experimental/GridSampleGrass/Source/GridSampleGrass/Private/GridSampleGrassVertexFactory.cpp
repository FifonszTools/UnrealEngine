// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GridSampleGrassVertexFactory.h"

#include "DataDrivenShaderPlatformInfo.h"
#include "MaterialDomain.h"
#include "MeshDrawShaderBindings.h"
#include "MeshMaterialShader.h"
#include "ShaderPlatformCachedIniValue.h"

static TAutoConsoleVariable<int32> CVarGridSampleGrassManualVertexFetch(
	TEXT("r.GridSampleGrass.ManualVertexFetch"),
	1,
	TEXT("Grass vertex fetch mode.\n")
	TEXT(" 0: vertex streams\n")
	TEXT(" 1: manual buffer fetch (default)"),
	ECVF_ReadOnly | ECVF_RenderThreadSafe);

IMPLEMENT_GLOBAL_SHADER_PARAMETER_STRUCT(FGridSampleGrassVFUniformParameters, "GridSampleGrassVF");
IMPLEMENT_GLOBAL_SHADER_PARAMETER_STRUCT(FGridSampleGrassManualFetchVFUniformParameters, "GridSampleGrassManualFetchVF");

class FGridSampleGrassVertexFactoryShaderParameters : public FVertexFactoryShaderParameters
{
	DECLARE_TYPE_LAYOUT(FGridSampleGrassVertexFactoryShaderParameters, NonVirtual);

public:
	void Bind(const FShaderParameterMap& ParameterMap)
	{
	}

	void GetElementShaderBindings(
		const FRenderSceneInterface* Scene,
		const FSceneView* View,
		const FMeshMaterialShader* Shader,
		const EVertexInputStreamType InputStreamType,
		ERHIFeatureLevel::Type FeatureLevel,
		const FVertexFactory* VertexFactory,
		const FMeshBatchElement& BatchElement,
		FMeshDrawSingleShaderBindings& ShaderBindings,
		FVertexInputStreamArray& VertexStreams) const
	{
		const FGridSampleGrassVertexFactory* GrassVertexFactory = static_cast<const FGridSampleGrassVertexFactory*>(VertexFactory);
		ShaderBindings.Add(Shader->GetUniformBufferParameter<FGridSampleGrassVFUniformParameters>(), GrassVertexFactory->GetUniformBuffer());
		const auto& FetchParameter = Shader->GetUniformBufferParameter<FGridSampleGrassManualFetchVFUniformParameters>();
		if (FetchParameter.IsBound())
		{
			ShaderBindings.Add(FetchParameter, GrassVertexFactory->GetFetchUniformBuffer());
		}
	}
};

IMPLEMENT_TYPE_LAYOUT(FGridSampleGrassVertexFactoryShaderParameters);

bool FGridSampleGrassVertexFactory::ShouldCompilePermutation(const FVertexFactoryShaderPermutationParameters& Parameters)
{
	// Opt-in only, without its own usage flag this would compile against every ISM material in the project.
	return (Parameters.MaterialParameters.MaterialDomain == MD_Surface && Parameters.MaterialParameters.bIsUsedWithGridSampleGrass) || Parameters.MaterialParameters.bIsSpecialEngineMaterial;
}

bool FGridSampleGrassImpostorVertexFactory::ShouldCompilePermutation(const FVertexFactoryShaderPermutationParameters& Parameters)
{
	return Parameters.MaterialParameters.bIsSpecialEngineMaterial || (FGridSampleGrassVertexFactory::ShouldCompilePermutation(Parameters) && Parameters.MaterialParameters.bIsMasked);
}

void FGridSampleGrassVertexFactory::GetPSOPrecacheVertexFetchElements(EShaderPlatform ShaderPlatform, EVertexInputStreamType VertexInputStreamType, FVertexDeclarationElementList& Elements)
{
	check(VertexInputStreamType == EVertexInputStreamType::Default);
	if (UsesManualVertexFetch(ShaderPlatform))
	{
		return;
	}

	// Per-vertex mesh data.
	Elements.Add(FVertexElement(0, 0, VET_Float3, 0, 0, false));
	Elements.Add(FVertexElement(1, 0, VET_PackedNormal, 1, 0, false));
	Elements.Add(FVertexElement(2, 0, VET_Color, 2, 0, false));
	Elements.Add(FVertexElement(3, 0, VET_Half2, 3, 0, false));

	// Per-instance packed record.
	Elements.Add(FVertexElement(4, 0, VET_UShort2N, 8, 0, true));
	Elements.Add(FVertexElement(4, 4, VET_UByte4N, 9, 0, true));
	Elements.Add(FVertexElement(4, 8, VET_UByte4N, 10, 0, true));
	Elements.Add(FVertexElement(4, 12, VET_Float1, 11, 0, true));
}

void FGridSampleGrassVertexFactory::SetData(FRHICommandListBase& RHICmdList, const FDataType& InData)
{
	Data = InData;
	UpdateRHI(RHICmdList);
}

void FGridSampleGrassVertexFactory::InitRHI(FRHICommandListBase& RHICmdList)
{
	if (UsesManualVertexFetch(GetShaderPlatform()))
	{
		InitDeclaration(FVertexDeclarationElementList());
		return;
	}

	// Every stream is mandatory: the runtime declaration must keep the fixed stream indices GetPSOPrecacheVertexFetchElements declares, or precached PSOs never match.
	check(Data.PositionComponent.VertexBuffer && Data.NormalComponent.VertexBuffer && Data.ColorComponent.VertexBuffer && Data.TexCoordComponent.VertexBuffer && Data.InstanceBuffer);

	FVertexDeclarationElementList Elements;
	Elements.Add(AccessStreamComponent(Data.PositionComponent, 0));
	Elements.Add(AccessStreamComponent(Data.NormalComponent, 1));
	Elements.Add(AccessStreamComponent(Data.ColorComponent, 2));
	Elements.Add(AccessStreamComponent(Data.TexCoordComponent, 3));

	FVertexStream InstanceStream;
	InstanceStream.VertexBuffer = Data.InstanceBuffer;
	InstanceStream.Stride = (uint16)GridSampleGrassInstanceRecordBytes;
	InstanceStream.Offset = Data.InstanceStreamOffset;
	InstanceStream.VertexStreamUsage = EVertexStreamUsage::Instancing;
	Streams.Add(InstanceStream);
	const uint8 InstanceStreamIndex = (uint8)(Streams.Num() - 1);

	Elements.Add(FVertexElement(InstanceStreamIndex, 0, VET_UShort2N, 8, (uint16)GridSampleGrassInstanceRecordBytes, true));
	Elements.Add(FVertexElement(InstanceStreamIndex, 4, VET_UByte4N, 9, (uint16)GridSampleGrassInstanceRecordBytes, true));
	Elements.Add(FVertexElement(InstanceStreamIndex, 8, VET_UByte4N, 10, (uint16)GridSampleGrassInstanceRecordBytes, true));
	Elements.Add(FVertexElement(InstanceStreamIndex, 12, VET_Float1, 11, (uint16)GridSampleGrassInstanceRecordBytes, true));

	InitDeclaration(Elements);
	check(IsValidRef(GetDeclaration()));
}

IMPLEMENT_VERTEX_FACTORY_PARAMETER_TYPE(FGridSampleGrassVertexFactory, SF_Vertex, FGridSampleGrassVertexFactoryShaderParameters);
// The compact color path reconstructs debug tint in the PS from the same per-draw buffer.
IMPLEMENT_VERTEX_FACTORY_PARAMETER_TYPE(FGridSampleGrassImpostorVertexFactory, SF_Vertex, FGridSampleGrassVertexFactoryShaderParameters);
IMPLEMENT_VERTEX_FACTORY_PARAMETER_TYPE(FGridSampleGrassImpostorVertexFactory, SF_Pixel, FGridSampleGrassVertexFactoryShaderParameters);

void FGridSampleGrassImpostorVertexFactory::ModifyCompilationEnvironment(const FVertexFactoryShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
{
	FGridSampleGrassVertexFactory::ModifyCompilationEnvironment(Parameters, OutEnvironment);
	OutEnvironment.SetDefine(TEXT("GRIDSAMPLEGRASS_IMPOSTOR"), 1);
}

void FGridSampleGrassVertexFactory::ModifyCompilationEnvironment(const FVertexFactoryShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
{
	FVertexFactory::ModifyCompilationEnvironment(Parameters, OutEnvironment);
	OutEnvironment.SetDefine(TEXT("GRIDSAMPLEGRASS_MANUAL_FETCH"), UsesManualVertexFetch(Parameters.Platform));

	// Avoid half-precision shader compiler errors in mobile preview.
	if (IsSimulatedPlatform(Parameters.Platform))
	{
		OutEnvironment.SetDefine(TEXT("FORCE_FLOATS"), 1);
	}
}

bool FGridSampleGrassVertexFactory::UsesManualVertexFetch(EShaderPlatform Platform)
{
	static FShaderPlatformCachedIniValue<int32> ManualVertexFetch(CVarGridSampleGrassManualVertexFetch.AsVariable());
	return ManualVertexFetch.Get(Platform) != 0;
}

IMPLEMENT_VERTEX_FACTORY_TYPE(FGridSampleGrassVertexFactory, "/Plugin/GridSampleGrass/Private/GridSampleGrassVertexFactory.ush",
	  EVertexFactoryFlags::UsedWithMaterials
	| EVertexFactoryFlags::SupportsDynamicLighting
	| EVertexFactoryFlags::SupportsPSOPrecaching
);

IMPLEMENT_VERTEX_FACTORY_TYPE(FGridSampleGrassImpostorVertexFactory, "/Plugin/GridSampleGrass/Private/GridSampleGrassVertexFactory.ush",
	  EVertexFactoryFlags::UsedWithMaterials
	| EVertexFactoryFlags::SupportsDynamicLighting
	| EVertexFactoryFlags::SupportsPSOPrecaching
);
