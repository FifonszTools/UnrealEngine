// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SkinnedGeometryVertexFactory.h"
#include "GPUSkinVertexFactory.h"
#include "Rendering/ColorVertexBuffer.h"
#include "StaticMeshVertexData.h"
#include "StaticMeshResources.h"
#include "SkinningCacheDefinitions.h"
#include "RenderUtils.h"
#include "PSOPrecache.h"

FSkinnedGeometryVertexFactory::FSkinnedGeometryVertexFactory(
	ERHIFeatureLevel::Type InFeatureLevel,
	const char* InDebugName,
	ESource InSource,
	EVertexAttributeFlags InVertexAttributeMask,
	uint32 InNumVertices)
	: FLocalVertexFactory(InFeatureLevel, InDebugName)
	, NumVertices(InNumVertices)
	, Source(InSource)
	, VertexAttributesRequested(InVertexAttributeMask)
{
	if (Source == ESource::Buffers)
	{
		UniformFlags = uint32(ELocalVertexFactoryFlags::GPUSkinPassThrough);
	}
}

TUniquePtr<FSkinnedGeometryVertexFactory> FSkinnedGeometryVertexFactory::CreateForSkinningCache(
	FRHICommandListBase& RHICmdList,
	ERHIFeatureLevel::Type FeatureLevel,
	const char* DebugName,
	const FStaticMeshVertexBuffers& StaticVertexBuffers,
	const FColorVertexBuffer* ColorVertexBuffer,
	bool bIsInstanced)
{
	const uint32 NumVertices = StaticVertexBuffers.PositionVertexBuffer.GetNumVertices();
	EVertexFetch VertexFetch = GetSkinningCacheVertexFetch(GetFeatureLevelShaderPlatform(FeatureLevel));

	if (VertexFetch == EVertexFetch::MeshViews)
	{
		const bool bFitsTypedViews = uint64(NumVertices) * 3 <= UE::SkinningCache::GetMaxTypedViewElements();
		const bool bHasMeshViews = !bIsInstanced && bFitsTypedViews;
		VertexFetch = bHasMeshViews ? EVertexFetch::MeshViews : EVertexFetch::ShaderResource;
	}

	const bool bHasStreamSlots = (VertexFetch != EVertexFetch::ShaderResource);
	const EVertexAttributeFlags StreamAttributes = EVertexAttributeFlags::Position | EVertexAttributeFlags::Tangent | EVertexAttributeFlags::PreviousPosition;
	TUniquePtr<FSkinnedGeometryVertexFactory> VertexFactory(new FSkinnedGeometryVertexFactory(FeatureLevel, DebugName, ESource::SkinningCache, bHasStreamSlots ? StreamAttributes : EVertexAttributeFlags::None, NumVertices));

	const FDataType Data = MakeSkinningCacheData(VertexFactory.Get(), StaticVertexBuffers, ColorVertexBuffer, VertexFetch);
	VertexFactory->VertexFetch = VertexFetch;
	VertexFactory->bIsInstanced = bIsInstanced;

	if (bHasStreamSlots)
	{
		VertexFactory->StreamsPreSkinnedTangentSRV = StaticVertexBuffers.StaticMeshVertexBuffer.GetOrCreateTangentsSRV(RHICmdList);
		VertexFactory->UniformFlags = uint32(ELocalVertexFactoryFlags::GPUSkinPassThrough | ELocalVertexFactoryFlags::SkinningCacheStreams);
	}
	else
	{
		const bool bHasHighPrecisionTangents = StaticVertexBuffers.StaticMeshVertexBuffer.GetUseHighPrecisionTangentBasis();
		const uint32 NumPoseBytes = UE::SkinningCache::GetNumPoseBytes(NumVertices, bHasHighPrecisionTangents);
		VertexFactory->UniformFlags = UE::HLSL::PackSkinningCacheVertexFactoryFlags(NumPoseBytes, bHasHighPrecisionTangents);
	}

	VertexFactory->SetData(RHICmdList, Data);
	VertexFactory->InitResource(RHICmdList);
	return VertexFactory;
}

TUniquePtr<FSkinnedGeometryVertexFactory> FSkinnedGeometryVertexFactory::CreateForBuffers(
	FRHICommandListBase& RHICmdList,
	ERHIFeatureLevel::Type FeatureLevel,
	EVertexAttributeFlags VertexAttributeMask,
	const FGPUBaseSkinVertexFactory& SourceVertexFactory)
{
	TUniquePtr<FSkinnedGeometryVertexFactory> VertexFactory(new FSkinnedGeometryVertexFactory(FeatureLevel, "FSkinnedGeometryVertexFactory", ESource::Buffers, VertexAttributeMask, SourceVertexFactory.GetNumVertices()));

	FDataType Data;
	SourceVertexFactory.CopyDataTypeForLocalVertexFactory(Data);
	VertexFactory->SetData(RHICmdList, Data);
	VertexFactory->InitResource(RHICmdList);
	return VertexFactory;
}

FSkinnedGeometryVertexFactory::EVertexFetch FSkinnedGeometryVertexFactory::GetSkinningCacheVertexFetch(EShaderPlatform ShaderPlatform)
{
	if (!RHISupportsManualVertexFetch(ShaderPlatform))
	{
		return EVertexFetch::VertexStream;
	}

	const uint64 EntryAlignmentBytes = UE::SkinningCache::GetEntryAlignmentBytes();
	bool bHasMeshViews = true;
	for (const EPixelFormat Format : { PF_R32_FLOAT, PF_R8G8B8A8_SNORM, PF_R16G16B16A16_SNORM })
	{
		const uint64 ViewAlignment = RHIGetMinimumAlignmentForBufferBackedSRV(Format);
		bHasMeshViews &= (EntryAlignmentBytes % ViewAlignment) == 0;
	}

	return bHasMeshViews ? EVertexFetch::MeshViews : EVertexFetch::ShaderResource;
}

FLocalVertexFactory::FDataType FSkinnedGeometryVertexFactory::MakeSkinningCacheData(
	const FVertexFactory* VertexFactory,
	const FStaticMeshVertexBuffers& StaticVertexBuffers,
	const FColorVertexBuffer* ColorVertexBuffer,
	EVertexFetch VertexFetch)
{
	FDataType Data;
	StaticVertexBuffers.PositionVertexBuffer.BindPositionVertexBuffer(VertexFactory, Data);
	StaticVertexBuffers.StaticMeshVertexBuffer.BindTangentVertexBuffer(VertexFactory, Data);
	StaticVertexBuffers.StaticMeshVertexBuffer.BindPackedTexCoordVertexBuffer(VertexFactory, Data);
	StaticVertexBuffers.StaticMeshVertexBuffer.BindLightMapVertexBuffer(VertexFactory, Data, 0);

	if (ColorVertexBuffer)
	{
		ColorVertexBuffer->BindColorVertexBuffer(VertexFactory, Data);
	}

	if (VertexFetch == EVertexFetch::MeshViews)
	{
		Data.PreSkinPositionComponentSRV = Data.PositionComponentSRV;
		Data.PositionComponent.VertexStreamUsage |= EVertexStreamUsage::Overridden;
	}

	if (VertexFetch == EVertexFetch::VertexStream)
	{
		Data.PreSkinPositionComponent = Data.PositionComponent;
		Data.PositionComponent.VertexStreamUsage |= EVertexStreamUsage::Overridden;
		Data.TangentBasisComponents[0].VertexStreamUsage |= EVertexStreamUsage::Overridden;
		Data.TangentBasisComponents[1].VertexStreamUsage |= EVertexStreamUsage::Overridden;
		Data.PreviousPositionComponent = FVertexStreamComponent(&GNullVertexBuffer, 0, 3 * sizeof(float), VET_Float3, EVertexStreamUsage::Overridden);
	}

	return Data;
}

void FSkinnedGeometryVertexFactory::AddSkinningCachePSOPrecacheData(
	ERHIFeatureLevel::Type FeatureLevel,
	const FStaticMeshVertexBuffers& StaticVertexBuffers,
	const FColorVertexBuffer* ColorVertexBuffer,
	FPSOPrecacheVertexFactoryDataList& OutVertexFactoryDataList)
{
	const EShaderPlatform ShaderPlatform = GetFeatureLevelShaderPlatform(FeatureLevel);
	const bool bHasVertexStreams = UE::SkinningCache::IsEnabled(ShaderPlatform) && (GetSkinningCacheVertexFetch(ShaderPlatform) == EVertexFetch::VertexStream);
	if (!bHasVertexStreams)
	{
		return;
	}

	FDataType Data = MakeSkinningCacheData(nullptr, StaticVertexBuffers, ColorVertexBuffer, EVertexFetch::VertexStream);

	const bool bSupportsManualVertexFetch = false;
	FVertexDeclarationElementList VertexElements;
	FLocalVertexFactory::GetVertexElements(FeatureLevel, EVertexInputStreamType::Default, bSupportsManualVertexFetch, Data, VertexElements);
	OutVertexFactoryDataList.AddUnique(FPSOPrecacheVertexFactoryData(&FLocalVertexFactory::StaticType, VertexElements));
}

bool FSkinnedGeometryVertexFactory::IsInstancedSkinningCacheDraw(const FVertexFactory* VertexFactory)
{
	if (VertexFactory->GetType() != &FLocalVertexFactory::StaticType)
	{
		return false;
	}

	const uint32 SkinningCacheFlags = uint32(ELocalVertexFactoryFlags::SkinningCache | ELocalVertexFactoryFlags::SkinningCacheStreams);
	const bool bIsSkinningCacheSource = (static_cast<const FLocalVertexFactory*>(VertexFactory)->GetUniformFlags() & SkinningCacheFlags) != 0;
	return bIsSkinningCacheSource && static_cast<const FSkinnedGeometryVertexFactory*>(VertexFactory)->bIsInstanced;
}

bool FSkinnedGeometryVertexFactory::SupportsPositionOnlyStream() const
{
	return Source == ESource::SkinningCache && VertexFetch == EVertexFetch::ShaderResource && SupportsManualVertexFetch(GetFeatureLevel()) && FLocalVertexFactory::SupportsPositionOnlyStream();
}

bool FSkinnedGeometryVertexFactory::SupportsPositionAndNormalOnlyStream() const
{
	return Source == ESource::SkinningCache && VertexFetch == EVertexFetch::ShaderResource && SupportsManualVertexFetch(GetFeatureLevel()) && FLocalVertexFactory::SupportsPositionAndNormalOnlyStream();
}

void FSkinnedGeometryVertexFactory::ResetVertexAttributes(FRHICommandListBase& RHICmdList)
{
	for (int32 Index = 0; Index < EVertexAttribute::NumAttributes; ++Index)
	{
		if (FRHIStreamSourceSlot* Slot = StreamSourceSlots[Index])
		{
			RHICmdList.UpdateStreamSourceSlot(Slot, SourceStreamBuffers[Index]);
		}
	}

	for (int32 Index = 0; Index < EShaderResource::NumShaderResources; ++Index)
	{
		SRVs[Index] = nullptr;
	}

	UpdatedFrameNumber = ~0U;
}

FSkinnedGeometryVertexFactory::FStreamSlots FSkinnedGeometryVertexFactory::GetStreamSlots() const
{
	if (Source != ESource::SkinningCache)
	{
		return {};
	}

	FStreamSlots Slots;
	Slots.Positions = StreamSourceSlots[EVertexAttribute::VertexPosition];
	Slots.Tangents = StreamSourceSlots[EVertexAttribute::VertexTangent];
	Slots.PreviousPositions = StreamSourceSlots[EVertexAttribute::VertexPreviousPosition];
	Slots.StaticPositions = SourceStreamBuffers[EVertexAttribute::VertexPosition];
	Slots.StaticTangents = SourceStreamBuffers[EVertexAttribute::VertexTangent];

	if (VertexFetch == EVertexFetch::MeshViews)
	{
		Slots.LooseParametersUniformBuffer = LooseParametersUniformBuffer;
		Slots.StaticPositionsView = Data.PositionComponentSRV;
		Slots.StaticTangentsView = Data.TangentsSRV;
		Slots.NumVertices = NumVertices;
	}

	return Slots;
}

void FSkinnedGeometryVertexFactory::InitRHI(FRHICommandListBase& RHICmdList)
{
	if (Source == ESource::SkinningCache)
	{
		const bool bHasVertexStreams = (VertexFetch == EVertexFetch::VertexStream);
		const bool bHasMeshViews = (VertexFetch == EVertexFetch::MeshViews);
		const bool bHasStreamSlots = (VertexFetch != EVertexFetch::ShaderResource);
		if (bHasStreamSlots)
		{
			FRHIBuffer* Positions = Data.PositionComponent.VertexBuffer->GetRHI();
			FRHIBuffer* Tangents = Data.TangentBasisComponents[0].VertexBuffer->GetRHI();
			SourceStreamBuffers[EVertexAttribute::VertexPosition] = Positions;
			SourceStreamBuffers[EVertexAttribute::VertexTangent] = Tangents;
			SourceStreamBuffers[EVertexAttribute::VertexPreviousPosition] = Positions;
			StreamSourceSlots[EVertexAttribute::VertexPosition] = FRHIStreamSourceSlot::Create(Positions);
			StreamSourceSlots[EVertexAttribute::VertexTangent] = FRHIStreamSourceSlot::Create(Tangents);
			StreamSourceSlots[EVertexAttribute::VertexPreviousPosition] = FRHIStreamSourceSlot::Create(Positions);

			const EVertexAttributeFlags StreamAttributes = EVertexAttributeFlags::Position | EVertexAttributeFlags::Tangent | EVertexAttributeFlags::PreviousPosition;
			VertexAttributesToBind = bHasMeshViews ? EVertexAttributeFlags::Position : StreamAttributes;

			FRHIShaderResourceView* StaticPositionsView = bHasMeshViews ? Data.PositionComponentSRV : GNullVertexBuffer.VertexBufferSRV.GetReference();
			FSkinnedGeometryVertexFactoryLooseParameters LooseParameters;
			LooseParameters.FrameNumber = -1;
			LooseParameters.PositionBuffer = StaticPositionsView;
			LooseParameters.PreviousPositionBuffer = StaticPositionsView;
			LooseParameters.PreSkinnedTangentBuffer = StreamsPreSkinnedTangentSRV ? StreamsPreSkinnedTangentSRV.GetReference() : GNullVertexBuffer.VertexBufferSRV.GetReference();
			LooseParameters.TangentBuffer = bHasMeshViews ? Data.TangentsSRV : GNullVertexBuffer.VertexBufferSRV.GetReference();
			LooseParametersUniformBuffer = TUniformBufferRef<FSkinnedGeometryVertexFactoryLooseParameters>::CreateUniformBufferImmediate(LooseParameters, UniformBuffer_MultiFrame);
		}

		FLocalVertexFactory::InitRHI(RHICmdList);

		if (bHasVertexStreams)
		{
			const int32 StreamIndex = Streams.IndexOfByPredicate([](const FVertexStream& Stream)
			{
				return Stream.VertexBuffer == &GNullVertexBuffer && EnumHasAnyFlags(Stream.VertexStreamUsage, EVertexStreamUsage::Overridden);
			});

			check(StreamIndex != INDEX_NONE);
			PreviousPositionStreamIndex = uint8(StreamIndex);
		}

		return;
	}

	const bool bSupportsManualVertexFetch = SupportsManualVertexFetch(GetFeatureLevel());

	// Don't bother binding streams that are using manual vertex fetch.
	const auto IsManualVertexFetch = [bSupportsManualVertexFetch] (const FVertexStreamComponent& Component)
	{
		return bSupportsManualVertexFetch && EnumHasAnyFlags(Component.VertexStreamUsage, EVertexStreamUsage::ManualFetch);
	};

	const auto GetVertexBufferRHI = [] (const FVertexBuffer* VertexBuffer) -> FRHIBuffer*
	{
		return VertexBuffer ? VertexBuffer->GetRHI() : GNullVertexBuffer.GetRHI();
	};

	if (EnumHasAnyFlags(VertexAttributesRequested, EVertexAttributeFlags::Position))
	{
		FRHIBuffer* Buffer = GetVertexBufferRHI(Data.PositionComponent.VertexBuffer);
		SourceStreamBuffers[EVertexAttribute::VertexPosition] = Buffer;
		StreamSourceSlots[EVertexAttribute::VertexPosition] = FRHIStreamSourceSlot::Create(Buffer);
		Data.PositionComponent.Offset = 0;
		Data.PositionComponent.VertexStreamUsage |= EVertexStreamUsage::Overridden;
		Data.PositionComponent.Stride = 3 * sizeof(float);
		VertexAttributesToBind |= EVertexAttributeFlags::Position;
	}

	if (EnumHasAnyFlags(VertexAttributesRequested, EVertexAttributeFlags::Color))
	{
		// A LOD without colors reads the null color buffer with stride 0. A per-vertex stream would read past it, so such a LOD
		// keeps the null layout and draws without the deformer's colors.
		const bool bHasColorStream = Data.ColorComponent.Stride > 0;
		if (!IsManualVertexFetch(Data.ColorComponent) && bHasColorStream)
		{
			FRHIBuffer* Buffer = GetVertexBufferRHI(Data.ColorComponent.VertexBuffer);
			SourceStreamBuffers[EVertexAttribute::VertexColor] = Buffer;
			StreamSourceSlots[EVertexAttribute::VertexColor] = FRHIStreamSourceSlot::Create(Buffer);
			Data.ColorComponent.Offset = 0;
			Data.ColorComponent.Type = VET_Color;
			Data.ColorComponent.VertexStreamUsage |= EVertexStreamUsage::Overridden;
			Data.ColorComponent.Stride = sizeof(uint32);

			VertexAttributesToBind |= EVertexAttributeFlags::Color;
		}

		// Full vertex indexing; a LOD without colors keeps the null buffer's single-entry mask until the deformer supplies colors (UpdateUniformBuffer).
		if (bHasColorStream)
		{
			Data.ColorIndexMask = ~0u;
		}
	}

	if (Data.TangentsSRV)
	{
		PreSkinnedTangentSRV = Data.TangentsSRV;
	}

	// TODO: SkinCache can work with PF_R8G8B8A8_SNORM, however Deformers expect PF_R16G16B16A16_SNORM
	// User need to pass an expected format into VF
	TangentFormat = PF_R16G16B16A16_SNORM;
	if (IsOpenGLPlatform(GMaxRHIShaderPlatform))
	{
		// See SkinCache TangentFormat
		TangentFormat = PF_R16G16B16A16_SINT;
	}

	if (EnumHasAnyFlags(VertexAttributesRequested, EVertexAttributeFlags::Tangent) && !IsManualVertexFetch(Data.TangentBasisComponents[0]))
	{
		EVertexElementType VtxType = (TangentFormat == PF_R8G8B8A8_SNORM) ? VET_PackedNormal : VET_Short4N;
		uint32 Stride = (TangentFormat == PF_R8G8B8A8_SNORM) ? 8 : 16;
		uint32 Offset = (TangentFormat == PF_R8G8B8A8_SNORM) ? 4 : 8;
		
		FRHIBuffer* Buffer = GetVertexBufferRHI(Data.TangentBasisComponents[0].VertexBuffer);
		SourceStreamBuffers[EVertexAttribute::VertexTangent] = Buffer;
		StreamSourceSlots[EVertexAttribute::VertexTangent] = FRHIStreamSourceSlot::Create(Buffer);
		Data.TangentBasisComponents[0].VertexStreamUsage |= EVertexStreamUsage::Overridden;
		Data.TangentBasisComponents[0].Offset = 0;
		Data.TangentBasisComponents[0].Type = VtxType;
		Data.TangentBasisComponents[0].Stride = Stride;
		Data.TangentBasisComponents[1].VertexStreamUsage |= EVertexStreamUsage::Overridden;
		Data.TangentBasisComponents[1].Offset = Offset;
		Data.TangentBasisComponents[1].Type = VtxType;
		Data.TangentBasisComponents[1].Stride = Stride;
		VertexAttributesToBind |= EVertexAttributeFlags::Tangent;
	}

	FSkinnedGeometryVertexFactoryLooseParameters LooseParameters;
	LooseParameters.FrameNumber = -1;
	LooseParameters.PositionBuffer = GNullVertexBuffer.VertexBufferSRV;
	LooseParameters.PreviousPositionBuffer = GNullVertexBuffer.VertexBufferSRV;
	LooseParameters.PreSkinnedTangentBuffer = GNullVertexBuffer.VertexBufferSRV;
	LooseParameters.TangentBuffer = GNullVertexBuffer.VertexBufferSRV;
	LooseParametersUniformBuffer = TUniformBufferRef<FSkinnedGeometryVertexFactoryLooseParameters>::CreateUniformBufferImmediate(LooseParameters, UniformBuffer_MultiFrame);

	FLocalVertexFactory::InitRHI(RHICmdList);
}

void FSkinnedGeometryVertexFactory::GetVertexElements(ERHIFeatureLevel::Type FeatureLevel, EVertexInputStreamType InputStreamType, bool bSupportsManualVertexFetch, FLocalVertexFactory::FDataType& Data, FVertexDeclarationElementList& Elements)
{
	// This is used only for PSO pre-caching
	// See the tangents setup in InitRHI
	if (!bSupportsManualVertexFetch)
	{
		Data.TangentBasisComponents[0].Type = VET_Short4N;
		Data.TangentBasisComponents[0].Stride = 16;
		Data.TangentBasisComponents[0].Offset = 0;
		Data.TangentBasisComponents[1].Type = VET_Short4N;
		Data.TangentBasisComponents[1].Stride = 16;
		Data.TangentBasisComponents[1].Offset = 8;
	}
		
	return FLocalVertexFactory::GetVertexElements(FeatureLevel, InputStreamType, bSupportsManualVertexFetch, Data, Elements);
}

void FSkinnedGeometryVertexFactory::UpdateUniformBuffer(FRHICommandListBase& RHICmdList, const FGPUBaseSkinVertexFactory* InSourceVertexFactory)
{
	if (RHISupportsManualVertexFetch(GetFeatureLevelShaderPlatform(GetFeatureLevel())))
	{
		Data.TangentsSRV = SRVs[EShaderResource::Tangent] ? SRVs[EShaderResource::Tangent] : (FRHIShaderResourceView*)InSourceVertexFactory->GetTangentsSRV();
		Data.ColorComponentsSRV = SRVs[EShaderResource::Color] ? SRVs[EShaderResource::Color] : (FRHIShaderResourceView*)InSourceVertexFactory->GetColorComponentsSRV();
		Data.ColorIndexMask = SRVs[EShaderResource::Color] ? ~0u : InSourceVertexFactory->GetColorIndexMask();
		Data.TextureCoordinatesSRV = SRVs[EShaderResource::TexCoord] ? SRVs[EShaderResource::TexCoord] : (FRHIShaderResourceView*)InSourceVertexFactory->GetTextureCoordinatesSRV();

		const int32 DefaultBaseVertexIndex = 0;
		const int32 DefaultPreSkinBaseVertexIndex = 0;
		FLocalVertexFactoryUniformShaderParameters Parameters;
		GetLocalVFUniformShaderParameters(Parameters, this, Data.LODLightmapDataIndex, nullptr, DefaultBaseVertexIndex, DefaultPreSkinBaseVertexIndex);
		UniformBuffer.UpdateUniformBufferImmediate(RHICmdList, Parameters);
	}
}

void FSkinnedGeometryVertexFactory::UpdateLooseUniformBuffer(FRHICommandListBase& RHICmdList, const FGPUBaseSkinVertexFactory* InSourceVertexFactory, uint32 InFrameNumber)
{
	FRHIShaderResourceView* PositionSRV = SRVs[EShaderResource::Position] != nullptr ? SRVs[EShaderResource::Position] : (FRHIShaderResourceView*)InSourceVertexFactory->GetPositionsSRV();
	FRHIShaderResourceView* PrevPositionSRV = SRVs[EShaderResource::PreviousPosition] != nullptr ? SRVs[EShaderResource::PreviousPosition] : PositionSRV;

	FSkinnedGeometryVertexFactoryLooseParameters Parameters;
	Parameters.FrameNumber = InFrameNumber;
	Parameters.PositionBuffer = PositionSRV;
	Parameters.PreviousPositionBuffer = PrevPositionSRV;
	if (PreSkinnedTangentSRV)
	{
		Parameters.PreSkinnedTangentBuffer = PreSkinnedTangentSRV;
	}
	else
	{
		Parameters.PreSkinnedTangentBuffer = GNullVertexBuffer.VertexBufferSRV;
	}

	Parameters.TangentBuffer = GNullVertexBuffer.VertexBufferSRV;
	LooseParametersUniformBuffer.UpdateUniformBufferImmediate(RHICmdList, Parameters);
}

void FSkinnedGeometryVertexFactory::SetVertexAttributes(FRHICommandListBase& RHICmdList, const FGPUBaseSkinVertexFactory* InSourceVertexFactory, const FAddVertexAttributeDesc& InDesc)
{
	check(Source == ESource::Buffers);

	// Check for modified SRVs.
	bool bNeedUniformBufferUpdate = false;
	bool bNeedLooseUniformBufferUpdate = false;
	for (int32 Index = 0; Index < EShaderResource::NumShaderResources; ++Index)
	{
		if (SRVs[Index] != InDesc.SRVs[Index])
		{
			SRVs[Index] = InDesc.SRVs[Index];

			if (Index == EShaderResource::Position || Index == EShaderResource::PreviousPosition)
			{
				// Position SRVs are stored in the "loose" uniform buffer.
				bNeedLooseUniformBufferUpdate = true;
			}
			else
			{
				// All other SRVs are stored in the main vertex factory uniform buffer.
				bNeedUniformBufferUpdate = true;
			}
		}
	}

	if (bNeedUniformBufferUpdate || bNeedLooseUniformBufferUpdate)
	{
		for (int32 Index = 0; Index < EVertexAttribute::NumAttributes; ++Index)
		{
			if (FRHIStreamSourceSlot* Slot = StreamSourceSlots[Index])
			{
				RHICmdList.UpdateStreamSourceSlot(Slot, InDesc.StreamBuffers[Index] ? InDesc.StreamBuffers[Index] : SourceStreamBuffers[Index]);
			}
		}
	}

	if (UpdatedFrameNumber != InDesc.FrameNumber)
	{
		// Loose uniform buffer include the latest frame number.
		UpdatedFrameNumber = InDesc.FrameNumber;
		bNeedLooseUniformBufferUpdate = true;
	}

	if (bNeedUniformBufferUpdate)
	{
		UpdateUniformBuffer(RHICmdList, InSourceVertexFactory);
	}

	if (bNeedLooseUniformBufferUpdate)
	{
		UpdateLooseUniformBuffer(RHICmdList, InSourceVertexFactory, InDesc.FrameNumber);
	}
}

void FSkinnedGeometryVertexFactory::GetOverrideVertexStreams(FVertexInputStreamArray& VertexStreams) const
{
	for (int32 Index = 0; Index < EVertexAttribute::NumAttributes; ++Index)
	{
		if (EnumHasAnyFlags(VertexAttributesToBind, static_cast<EVertexAttributeFlags>(1 << Index)))
		{
			const int32 StreamIndex = (Index == EVertexAttribute::VertexPreviousPosition) ? PreviousPositionStreamIndex : Index;
			VertexStreams.Emplace(StreamIndex, 0, StreamSourceSlots[Index]);
		}
	}
}
