// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "ShaderParameters.h"
#include "ShaderParameterMacros.h"
#include "Components.h"
#include "VertexFactory.h"
#include "GlobalRenderResources.h"

#define UE_API ENGINE_API

class FMaterial;
class FRenderSceneInterface;
class FSceneView;
struct FMeshBatchElement;
enum EMaterialUsage : int;

/*=============================================================================
	LocalVertexFactory.h: Local vertex factory definitions.
=============================================================================*/

BEGIN_SHADER_PARAMETER_STRUCT(FLocalVertexFactoryInstanceDitherParameters, UE_API)
	SHADER_PARAMETER(FVector4f, InstancingViewZCompareZero)
	SHADER_PARAMETER(FVector4f, InstancingViewZCompareOne)
	SHADER_PARAMETER(FVector4f, InstancingViewZConstant)
	SHADER_PARAMETER(FVector4f, InstancingTranslatedWorldViewOriginZero)
	SHADER_PARAMETER(FVector4f, InstancingTranslatedWorldViewOriginOne)
END_SHADER_PARAMETER_STRUCT()

/** Bits of FLocalVertexFactoryUniformShaderParameters::Flags. Must match LOCAL_VF_FLAG_* in LocalVertexFactory.ush; the bits above SkinningCache hold its payload. */
enum class ELocalVertexFactoryFlags : uint32
{
	None = 0,
	GPUSkinPassThrough = 1 << 0,
	/** Vertex shaders read the skinning cache's positions, tangents and previous positions from vertex streams. */
	SkinningCacheStreams = 1 << 1,
	/** Vertex shaders read each instance's positions and tangents from the skinning cache. */
	SkinningCache = 1 << 2,
};
ENUM_CLASS_FLAGS(ELocalVertexFactoryFlags);

BEGIN_GLOBAL_SHADER_PARAMETER_STRUCT(FLocalVertexFactoryUniformShaderParameters,UE_API)
	SHADER_PARAMETER(FIntVector4,VertexFetch_Parameters)
	SHADER_PARAMETER_STRUCT_INCLUDE(FLocalVertexFactoryInstanceDitherParameters, InstanceDitherParameters)
	SHADER_PARAMETER(int32, PreSkinBaseVertexIndex)
	SHADER_PARAMETER(uint32,LODLightmapDataIndex)
	SHADER_PARAMETER(uint32,Flags)
	SHADER_PARAMETER_SRV(Buffer<float2>, VertexFetch_TexCoordBuffer)
	SHADER_PARAMETER_SRV(Buffer<float>, VertexFetch_PositionBuffer)
	SHADER_PARAMETER_SRV(Buffer<float>, VertexFetch_PreSkinPositionBuffer)
	SHADER_PARAMETER_SRV(Buffer<float4>, VertexFetch_PackedTangentsBuffer)
	SHADER_PARAMETER_SRV(Buffer<float4>, VertexFetch_ColorComponentsBuffer)
END_GLOBAL_SHADER_PARAMETER_STRUCT()

/** The skinned vertex buffers that a GPU skin pass-through local vertex factory binds beside its uniform buffer. */
BEGIN_GLOBAL_SHADER_PARAMETER_STRUCT(FSkinnedGeometryVertexFactoryLooseParameters, UE_API)
	SHADER_PARAMETER(uint32, FrameNumber)
	SHADER_PARAMETER_SRV(Buffer<float>, PositionBuffer)
	SHADER_PARAMETER_SRV(Buffer<float>, PreviousPositionBuffer)
	SHADER_PARAMETER_SRV(Buffer<float4>, PreSkinnedTangentBuffer)
	SHADER_PARAMETER_SRV(Buffer<float4>, TangentBuffer)
END_GLOBAL_SHADER_PARAMETER_STRUCT()

FLocalVertexFactoryInstanceDitherParameters MakeNullLocalVertexFactoryInstanceDitherParameters();

extern UE_API void GetLocalVFUniformShaderParameters(
	FLocalVertexFactoryUniformShaderParameters& UniformParameters,
	const class FLocalVertexFactory* VertexFactory, 
	uint32 LODLightmapDataIndex, 
	class FColorVertexBuffer* OverrideColorVertexBuffer, 
	int32 BaseVertexIndex,
	int32 PreSkinBaseVertexIndex
	);

extern UE_API TUniformBufferRef<FLocalVertexFactoryUniformShaderParameters> CreateLocalVFUniformBuffer(
	const class FLocalVertexFactory* VertexFactory, 
	uint32 LODLightmapDataIndex, 
	class FColorVertexBuffer* OverrideColorVertexBuffer, 
	int32 BaseVertexIndex,
	int32 PreSkinBaseVertexIndex,
	const FLocalVertexFactoryInstanceDitherParameters* OptionalInstanceDitherParameters = nullptr,
	EUniformBufferUsage UniformBufferUsage = UniformBuffer_MultiFrame
	);

extern UE_API void AddStaticMeshTextureCoordinateElements(
	int32 BaseTexCoordAttribute, 
	const TArrayView<FVertexStreamComponent>& TextureCoordinates, 
	FVertexDeclarationElementList& Elements,
	FVertexFactory::FVertexStreamList& InOutStreams);

/**
 */
UE_API bool DoesPlatformUseInstancedStaticMeshVertexFactory(const FStaticShaderPlatform Platform);

/**
 * A vertex factory which simply transforms explicit vertex attributes from local to world space.
 */
class FLocalVertexFactory : public FVertexFactory
{
	DECLARE_VERTEX_FACTORY_TYPE_API(FLocalVertexFactory, UE_API);
public:

	UE_API FLocalVertexFactory(ERHIFeatureLevel::Type InFeatureLevel, const char* InDebugName);

	UE_API virtual ~FLocalVertexFactory();

	struct FDataType : public FStaticMeshDataType
	{
		FVertexStreamComponent PreSkinPositionComponent;
		FVertexStreamComponent PreviousPositionComponent;
		FRHIShaderResourceView* PreSkinPositionComponentSRV = nullptr;
	#if WITH_EDITORONLY_DATA
		const class UStaticMesh* StaticMesh = nullptr;
		bool bIsCoarseProxy = false;
	#endif
	};

	/**
	 * Should we cache the material's shadertype on this platform with this vertex factory? 
	 */
	static UE_API bool ShouldCompilePermutation(const FVertexFactoryShaderPermutationParameters& Parameters);

	/** Whether materials with this usage compile for this vertex factory without the static mesh usage. */
	static UE_API bool CompilesWithoutStaticMeshUsage(EShaderPlatform Platform, EMaterialUsage Usage);

	static UE_API void ModifyCompilationEnvironment(const FVertexFactoryShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);
	static UE_API void ValidateCompiledResult(const FVertexFactoryType* Type, EShaderPlatform Platform, const FShaderParameterMap& ParameterMap, TArray<FString>& OutErrors);

	static UE_API void GetPSOPrecacheVertexFetchElements(EShaderPlatform ShaderPlatform, EVertexInputStreamType VertexInputStreamType, FVertexDeclarationElementList& Elements);
	static UE_API void GetVertexElements(ERHIFeatureLevel::Type FeatureLevel, EVertexInputStreamType InputStreamType, bool bSupportsManualVertexFetch, FDataType& Data, FVertexDeclarationElementList& Elements);

	/**
	 * An implementation of the interface used by TSynchronizedResource to update the resource with new data from the game thread.
	 */
	UE_API void SetData(FRHICommandListBase& RHICmdList, const FDataType& InData);

	UE_DEPRECATED(5.4, "SetData requires a command list.")
	UE_API void SetData(const FDataType& InData);

	/**
	* Copy the data from another vertex factory
	* @param Other - factory to copy from
	*/
	void Copy(const FLocalVertexFactory& Other);

	// FRenderResource interface.
	UE_API virtual void InitRHI(FRHICommandListBase& RHICmdList) override;
	virtual void ReleaseRHI() override
	{
		UniformBuffer.SafeRelease();
		FVertexFactory::ReleaseRHI();
	}

	UE_DEPRECATED(5.5, "SetColorOverrideStream is no longer used")
	inline void SetColorOverrideStream(FRHICommandList& RHICmdList, const FVertexBuffer* ColorVertexBuffer) const
	{
		checkf(ColorVertexBuffer->IsInitialized(), TEXT("Color Vertex buffer was not initialized! Name %s"), *ColorVertexBuffer->GetFriendlyName());
		checkf(IsInitialized() && EnumHasAnyFlags(EVertexStreamUsage::Overridden, Data.ColorComponent.VertexStreamUsage) && ColorStreamIndex > 0, TEXT("Per-mesh colors with bad stream setup! Name %s"), *ColorVertexBuffer->GetFriendlyName());
		RHICmdList.SetStreamSource(ColorStreamIndex, ColorVertexBuffer->VertexBufferRHI, 0);
	}

	void GetColorOverrideStream(const FVertexBuffer* ColorVertexBuffer, FVertexInputStreamArray& VertexStreams) const
	{
		checkf(ColorVertexBuffer->IsInitialized(), TEXT("Color Vertex buffer was not initialized! Name %s"), *ColorVertexBuffer->GetFriendlyName());
		checkf(IsInitialized() && EnumHasAnyFlags(EVertexStreamUsage::Overridden, Data.ColorComponent.VertexStreamUsage) && ColorStreamIndex > 0, TEXT("Per-mesh colors with bad stream setup! Name %s"), *ColorVertexBuffer->GetFriendlyName());

		VertexStreams.Add(FVertexInputStream(ColorStreamIndex, 0, ColorVertexBuffer->VertexBufferRHI));
	}

	virtual FShaderResourceViewRHIRef GetTriangleSortingPositionSRV() const override
	{
		return GetPositionsSRV();
	}

	inline FRHIShaderResourceView* GetPositionsSRV() const
	{
		return Data.PositionComponentSRV;
	}

	inline FRHIShaderResourceView* GetPreSkinPositionSRV() const
	{
		return Data.PreSkinPositionComponentSRV ? Data.PreSkinPositionComponentSRV : GNullColorVertexBuffer.VertexBufferSRV.GetReference();
	}

	inline FRHIShaderResourceView* GetTangentsSRV() const
	{
		return Data.TangentsSRV;
	}

	inline FRHIShaderResourceView* GetTextureCoordinatesSRV() const
	{
		return Data.TextureCoordinatesSRV;
	}

	inline FRHIShaderResourceView* GetColorComponentsSRV() const
	{
		return Data.ColorComponentsSRV;
	}

	inline const uint32 GetColorIndexMask() const
	{
		return Data.ColorIndexMask;
	}

	inline const int GetLightMapCoordinateIndex() const
	{
		return Data.LightMapCoordinateIndex;
	}

	inline const int GetNumTexcoords() const
	{
		return Data.NumTexCoords;
	}

	FRHIUniformBuffer* GetUniformBuffer() const
	{
		return UniformBuffer.GetReference();
	}

	/** FLocalVertexFactoryUniformShaderParameters::Flags. */
	uint32 GetUniformFlags() const
	{
		return UniformFlags;
	}

	inline const bool IsGPUSkinPassThrough() const
	{
		return (UniformFlags & uint32(ELocalVertexFactoryFlags::GPUSkinPassThrough)) != 0;
	}

	/** Adds the vertex streams that replace the static ones. Only GPU skin pass-through factories (IsGPUSkinPassThrough) have any. */
	virtual void GetOverrideVertexStreams(FVertexInputStreamArray& VertexStreams) const {}

	/** The FSkinnedGeometryVertexFactoryLooseParameters buffer of a GPU skin pass-through factory (IsGPUSkinPassThrough), null otherwise. */
	virtual FRHIUniformBuffer* GetLooseParametersUniformBuffer() const { return nullptr; }

#if WITH_EDITORONLY_DATA
	virtual bool IsCoarseProxyMesh() const override { return Data.bIsCoarseProxy; }

	inline const class UStaticMesh* GetStaticMesh() const { return Data.StaticMesh; }
#endif
		
protected:
	friend class FLocalVertexFactoryShaderParameters;
	friend class FSkeletalMeshSceneProxy;

	const FDataType& GetData() const { return Data; }
	
	static UE_API void GetVertexElements(
		ERHIFeatureLevel::Type FeatureLevel, 
		EVertexInputStreamType InputStreamType, 
		bool bSupportsManualVertexFetch,
		FDataType& Data, 
		FVertexDeclarationElementList& Elements, 
		FVertexStreamList& InOutStreams, 
		int32& OutColorStreamIndex);

	FDataType Data;
	TUniformBufferRef<FLocalVertexFactoryUniformShaderParameters> UniformBuffer;
	
	int32 ColorStreamIndex;
	uint32 UniformFlags = 0;

	struct FDebugName
	{
		FDebugName(const char* InDebugName)
#if !UE_BUILD_SHIPPING
			: DebugName(InDebugName)
#endif
		{}
	private:
#if !UE_BUILD_SHIPPING
		const char* DebugName;
#endif
	} DebugName;
};

/**
 * Shader parameters for all LocalVertexFactory derived classes.
 */
class FLocalVertexFactoryShaderParametersBase : public FVertexFactoryShaderParameters
{
	DECLARE_EXPORTED_TYPE_LAYOUT(FLocalVertexFactoryShaderParametersBase, UE_API, NonVirtual);
public:
	UE_API void Bind(const FShaderParameterMap& ParameterMap);

	UE_API void GetElementShaderBindingsBase(
		const FRenderSceneInterface* Scene,
		const FSceneView* View,
		const FMeshMaterialShader* Shader,
		const EVertexInputStreamType InputStreamType,
		ERHIFeatureLevel::Type FeatureLevel,
		const FVertexFactory* VertexFactory,
		const FMeshBatchElement& BatchElement,
		FRHIUniformBuffer* VertexFactoryUniformBuffer,
		FMeshDrawSingleShaderBindings& ShaderBindings,
		FVertexInputStreamArray& VertexStreams
		) const;

	FLocalVertexFactoryShaderParametersBase()
		: bAnySpeedTreeParamIsBound(false)
	{
	}

	// SpeedTree LOD parameter
	LAYOUT_FIELD(FShaderParameter, LODParameter);

	// True if LODParameter is bound, which puts us on the slow path in GetElementShaderBindings
	LAYOUT_FIELD(bool, bAnySpeedTreeParamIsBound);
};

/** Shader parameter class used by FLocalVertexFactory only - no derived classes. */
class FLocalVertexFactoryShaderParameters : public FLocalVertexFactoryShaderParametersBase
{
	DECLARE_TYPE_LAYOUT(FLocalVertexFactoryShaderParameters, NonVirtual);
public:
	void GetElementShaderBindings(
		const FRenderSceneInterface* Scene,
		const FSceneView* View,
		const FMeshMaterialShader* Shader,
		const EVertexInputStreamType InputStreamType,
		ERHIFeatureLevel::Type FeatureLevel,
		const FVertexFactory* VertexFactory,
		const FMeshBatchElement& BatchElement,
		FMeshDrawSingleShaderBindings& ShaderBindings,
		FVertexInputStreamArray& VertexStreams
	) const;
};

#undef UE_API
