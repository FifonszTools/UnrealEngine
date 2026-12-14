// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "LocalVertexFactory.h"
#include "RenderUtils.h"
#include "UniformBuffer.h"
#include "PSOPrecacheFwd.h"

#define UE_API ENGINE_API

class FColorVertexBuffer;
class FGPUBaseSkinVertexFactory;
struct FStaticMeshVertexBuffers;

/**
 * Local vertex factory whose draws read skinned vertices (same vertex factory type: no shaders of its own).
 * The source is either the skinning cache, or buffers written by a compute pass that override individual vertex attributes.
 */
class FSkinnedGeometryVertexFactory : public FLocalVertexFactory
{
public:
	enum class ESource : uint8
	{
		SkinningCache,
		Buffers,
	};

	/** How the vertex shader reads a skinning cache source's skinned vertices. */
	enum class EVertexFetch : uint8
	{
		/** Loads each instance's cache entry through its state word. */
		ShaderResource,
		/** The entry is bound as vertex streams. */
		VertexStream,
		/** Positions are bound as a vertex stream, the other attributes as per-mesh views of the entry. */
		MeshViews,
	};

	/** SRVs a Buffers source can provide. */
	enum EShaderResource
	{
		Position,
		PreviousPosition,
		Tangent,
		Color,
		TexCoord,
		NumShaderResources
	};

	/** Vertex attributes a Buffers source can override. */
	enum EVertexAttribute
	{
		VertexPosition,
		VertexTangent,
		VertexColor,
		VertexPreviousPosition,
		NumAttributes
	};

	enum class EVertexAttributeFlags : uint8
	{
		None = 0,
		Position = 1 << EVertexAttribute::VertexPosition,
		Tangent  = 1 << EVertexAttribute::VertexTangent,
		Color    = 1 << EVertexAttribute::VertexColor,
		PreviousPosition = 1 << EVertexAttribute::VertexPreviousPosition,
	};

	/** A skinning cache source's stream slots on vertex stream platforms, and the static buffers that draw without a cache entry. */
	struct FStreamSlots
	{
		TRefCountPtr<FRHIStreamSourceSlot> Positions;
		TRefCountPtr<FRHIStreamSourceSlot> Tangents;
		TRefCountPtr<FRHIStreamSourceSlot> PreviousPositions;
		FBufferRHIRef StaticPositions;
		FBufferRHIRef StaticTangents;

		/** Set where draws read tangents and previous positions through per-mesh views (EVertexFetch::MeshViews). */
		TUniformBufferRef<FSkinnedGeometryVertexFactoryLooseParameters> LooseParametersUniformBuffer;
		FShaderResourceViewRHIRef StaticPositionsView;
		FShaderResourceViewRHIRef StaticTangentsView;
		uint32 NumVertices = 0;
	};

	/** The buffers bound by SetVertexAttributes(). Null entries draw the static data. */
	struct FAddVertexAttributeDesc
	{
		FAddVertexAttributeDesc() : StreamBuffers(InPlace, nullptr), SRVs(InPlace, nullptr) {}

		/** Frame number of the update that wrote the buffers: previous positions are valid only in the frame after. */
		uint32 FrameNumber = ~0U;

		TStaticArray<FRHIBuffer*, EVertexAttribute::NumAttributes> StreamBuffers;

		/** Read by platforms with manual vertex fetch. */
		TStaticArray<FRHIShaderResourceView*, EShaderResource::NumShaderResources> SRVs;
	};

	/**
	 * An initialized vertex factory for a LOD's static streams, whose draws read each instance's cache entry.
	 * A factory that isn't instanced can have its cache entry bound per mesh (GetStreamSlots).
	 */
	static UE_API TUniquePtr<FSkinnedGeometryVertexFactory> CreateForSkinningCache(
		FRHICommandListBase& RHICmdList,
		ERHIFeatureLevel::Type FeatureLevel,
		const char* DebugName,
		const FStaticMeshVertexBuffers& StaticVertexBuffers,
		const FColorVertexBuffer* ColorVertexBuffer,
		bool bIsInstanced);

	/** How single meshes drawn from the skinning cache read their vertices on the platform. */
	static UE_API EVertexFetch GetSkinningCacheVertexFetch(EShaderPlatform ShaderPlatform);

	/** An initialized vertex factory for a LOD's skinned streams, whose requested attributes are overridden by SetVertexAttributes(). */
	static UE_API TUniquePtr<FSkinnedGeometryVertexFactory> CreateForBuffers(
		FRHICommandListBase& RHICmdList,
		ERHIFeatureLevel::Type FeatureLevel,
		EVertexAttributeFlags VertexAttributeMask,
		const FGPUBaseSkinVertexFactory& SourceVertexFactory);

	/** The draw reads each instance's skinning cache entry. */
	static UE_API bool IsInstancedSkinningCacheDraw(const FVertexFactory* VertexFactory);

	/** Adds the vertex declaration of a skinning cache source over StaticVertexBuffers, where its draws read vertex streams. */
	static UE_API void AddSkinningCachePSOPrecacheData(
		ERHIFeatureLevel::Type FeatureLevel,
		const FStaticMeshVertexBuffers& StaticVertexBuffers,
		const FColorVertexBuffer* ColorVertexBuffer,
		FPSOPrecacheVertexFactoryDataList& OutVertexFactoryDataList);

	ESource GetSource() const
	{
		return Source;
	}

	/** Empty slots unless a skinning cache source whose entry is bound per mesh (vertex streams or per-mesh views). */
	UE_API FStreamSlots GetStreamSlots() const;

	/** Draws the static data again. Doesn't reset the vertex factory itself: SetData() does. */
	void ResetVertexAttributes(FRHICommandListBase& RHICmdList);

	void SetVertexAttributes(FRHICommandListBase& RHICmdList, const FGPUBaseSkinVertexFactory* InSourceVertexFactory, const FAddVertexAttributeDesc& InDesc);

	virtual void GetOverrideVertexStreams(FVertexInputStreamArray& VertexStreams) const override;

	virtual FRHIUniformBuffer* GetLooseParametersUniformBuffer() const override
	{
		return LooseParametersUniformBuffer.GetReference();
	}

	EPixelFormat GetTangentFormat() const
	{
		return TangentFormat;
	}

	uint32 GetNumVertices() const
	{
		return NumVertices;
	}

	static UE_API void GetVertexElements(ERHIFeatureLevel::Type FeatureLevel, EVertexInputStreamType InputStreamType, bool bSupportsManualVertexFetch, FDataType& Data, FVertexDeclarationElementList& Elements);

	/** A skinning cache source's position-only streams hold the bind pose: its draws read cached vertices through manual vertex fetch. */
	virtual bool SupportsPositionOnlyStream() const override;
	virtual bool SupportsPositionAndNormalOnlyStream() const override;

	TUniformBufferRef<FSkinnedGeometryVertexFactoryLooseParameters> LooseParametersUniformBuffer;

protected:
	UE_API FSkinnedGeometryVertexFactory(
		ERHIFeatureLevel::Type InFeatureLevel,
		const char* InDebugName,
		ESource InSource,
		EVertexAttributeFlags InVertexAttributeMask,
		uint32 InNumVertices);

	UE_API virtual void InitRHI(FRHICommandListBase& RHICmdList) override;
	virtual void ReleaseRHI() override
	{
		LooseParametersUniformBuffer.SafeRelease();
		FLocalVertexFactory::ReleaseRHI();
	}

private:
	static FDataType MakeSkinningCacheData(
		const FVertexFactory* VertexFactory,
		const FStaticMeshVertexBuffers& StaticVertexBuffers,
		const FColorVertexBuffer* ColorVertexBuffer,
		EVertexFetch VertexFetch);

	void UpdateUniformBuffer(FRHICommandListBase& RHICmdList, const FGPUBaseSkinVertexFactory* InSourceVertexFactory);
	void UpdateLooseUniformBuffer(FRHICommandListBase& RHICmdList, const FGPUBaseSkinVertexFactory* InSourceVertexFactory, uint32 InFrameNumber);

	TStaticArray<FRHIBuffer*, EVertexAttribute::NumAttributes> SourceStreamBuffers{ InPlace, nullptr };
	TStaticArray<TRefCountPtr<FRHIStreamSourceSlot>, EVertexAttribute::NumAttributes> StreamSourceSlots;
	TStaticArray<FRHIShaderResourceView*, EShaderResource::NumShaderResources> SRVs{ InPlace, nullptr };
	FRHIShaderResourceView* PreSkinnedTangentSRV = nullptr;
	FShaderResourceViewRHIRef StreamsPreSkinnedTangentSRV;

	uint32 UpdatedFrameNumber = ~0u;
	uint32 NumVertices = 0;
	uint8 PreviousPositionStreamIndex = 0;

	ESource Source;
	EVertexAttributeFlags VertexAttributesRequested;
	EVertexAttributeFlags VertexAttributesToBind = EVertexAttributeFlags::None;
	EPixelFormat TangentFormat = PF_Unknown;
	EVertexFetch VertexFetch = EVertexFetch::ShaderResource;

	bool bIsInstanced = false;
};

#undef UE_API

ENUM_CLASS_FLAGS(FSkinnedGeometryVertexFactory::EVertexAttributeFlags)
