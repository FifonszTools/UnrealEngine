// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Serialization/MemoryLayout.h"
#include "MeshMaterialShader.h"
#include "NiagaraDefines.h"
#include "RHIStaticStates.h"

#define UE_API NIAGARAVERTEXFACTORIES_API

class FVertexFactoryType;

#if WITH_NIAGARA_RENDERER_READBACK
// Mesh draw bindings only carry uniform buffers and loose scalars, so the index buffer cannot be bound as a loose SRV
BEGIN_GLOBAL_SHADER_PARAMETER_STRUCT(FNiagaraVertexFactoryExportParameters, UE_API)
	SHADER_PARAMETER_SRV(Buffer<uint>, IndexBuffer)
	SHADER_PARAMETER_SRV(Buffer<float>, PositionBuffer)
	SHADER_PARAMETER_SRV(Buffer<uint>, IndirectArgs)
	SHADER_PARAMETER(uint32, FirstIndex)
	SHADER_PARAMETER(uint32, IndirectArgsOffset)
END_GLOBAL_SHADER_PARAMETER_STRUCT()
#endif

class FNiagaraVertexFactoryExportCS : public FMeshMaterialShader
{
	DECLARE_EXPORTED_SHADER_TYPE(FNiagaraVertexFactoryExportCS, MeshMaterial, UE_API);

public:
	static constexpr uint32 ThreadGroupSize = 64;

	UE_API FNiagaraVertexFactoryExportCS(const FMeshMaterialShaderType::CompiledShaderInitializerType& Initializer);
	FNiagaraVertexFactoryExportCS() = default;

	UE_API static bool IsEnabled();
	UE_API static bool SupportsVertexFactoryType(const FVertexFactoryType* VertexFactory);
	UE_API static bool IsMeshVertexFactoryType(const FVertexFactoryType* VertexFactory);

	static bool ShouldCompilePermutation(const FMeshMaterialShaderPermutationParameters& Parameters);
	static void ModifyCompilationEnvironment(const FMeshMaterialShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);

	void GetShaderBindings(
		const FRenderSceneInterface* Scene,
		ERHIFeatureLevel::Type FeatureLevel,
		const FPrimitiveSceneProxy* PrimitiveSceneProxy,
		const FMaterialRenderProxy& MaterialRenderProxy,
		const FMaterial& Material,
		const FMeshMaterialShaderElementDataBase& ShaderElementData,
		FMeshDrawSingleShaderBindings& ShaderBindings) const
	{
		FMeshMaterialShader::GetShaderBindings(Scene, FeatureLevel, PrimitiveSceneProxy, MaterialRenderProxy, Material, ShaderElementData, ShaderBindings);
	}

	void GetElementShaderBindings(
		const FShaderMapPointerTable& PointerTable,
		const FRenderSceneInterface* Scene,
		const FSceneView* ViewIfDynamicMeshCommand,
		const FVertexFactory* VertexFactory,
		const EVertexInputStreamType InputStreamType,
		ERHIFeatureLevel::Type FeatureLevel,
		const FPrimitiveSceneProxy* PrimitiveSceneProxy,
		const FMeshBatch& MeshBatch,
		const FMeshBatchElement& BatchElement,
		const FMeshMaterialShaderElementDataBase& ShaderElementData,
		FMeshDrawSingleShaderBindings& ShaderBindings,
		FVertexInputStreamArray& VertexStreams) const
	{
		FMeshMaterialShader::GetElementShaderBindings(PointerTable, Scene, ViewIfDynamicMeshCommand, VertexFactory, InputStreamType, FeatureLevel, PrimitiveSceneProxy, MeshBatch, BatchElement, ShaderElementData, ShaderBindings, VertexStreams);
	}

	LAYOUT_FIELD(FShaderParameter,			IsIndirectDraw);
	LAYOUT_FIELD(FShaderParameter,			NumInstances);
	LAYOUT_FIELD(FShaderParameter,			NumVerticesPerInstance);
	LAYOUT_FIELD(FShaderParameter,			bApplyWPO);
	LAYOUT_FIELD(FShaderParameter,			bWorldSpace);
	LAYOUT_FIELD(FShaderParameter,			SectionInfoOutputOffset);
	LAYOUT_FIELD(FShaderParameter,			PrimitiveId);

	LAYOUT_FIELD(FShaderParameter,			VertexStride);
	LAYOUT_FIELD(FShaderParameter,			VertexPositionOffset);
	LAYOUT_FIELD(FShaderParameter,			VertexColorOffset);
	LAYOUT_FIELD(FShaderParameter,			VertexTangentBasisOffset);
	LAYOUT_FIELD(FShaderParameter,			VertexTexCoordOffset);
	LAYOUT_FIELD(FShaderParameter,			VertexTexCoordNum);
	LAYOUT_FIELD(FShaderParameter,			VertexTexCoordBindings);
	LAYOUT_FIELD(FShaderParameter,			VertexOutputOffset);
	LAYOUT_FIELD(FShaderResourceParameter,	RWVertexData);
};

#undef UE_API
