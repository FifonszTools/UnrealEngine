// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	Metal4CommandEncoder.h: Metal 4 Command Encoder Implementation.
=============================================================================*/

#pragma once

#include "MetalEncoderCommon.h"
#include "MetalCommandBuffer.h"

class FMetal4BarrierData
{
public:
	FMetal4BarrierData() {}
	FMetal4BarrierData(MTL::Stages InBeforeStages,
					   MTL::Stages InAfterStages,
					   MTL4::VisibilityOptions InVisibility) : BeforeStages(InBeforeStages),
															AfterStages(InAfterStages),
															Visibility(InVisibility),
															bIsSet(true)
	{}

	MTL::Stages BeforeStages = 0;
	MTL::Stages AfterStages = 0;
	MTL4::VisibilityOptions Visibility = MTL4::VisibilityOptionNone;

	bool bIsSet = false;
};

/**
 * FMetal4CommandEncoder
 */
class FMetal4CommandEncoder final : public FMetalEncoderCommon
{
public:
	static constexpr bool bIsMetal4 = true;
	using FQueueType = FMetal4CommandQueue;

	FMetal4CommandEncoder(FMetalDevice& Device, FMetal4CommandQueue& CommandQueue);
	~FMetal4CommandEncoder();
	
	void Release(void);
	void Reset(void);

	void ResetLive(void);

	void StartCommandBuffer(void);
	void EndCommandBuffer(IRHICommandContext* Context);

	void WriteTimestamp(EMetal4TimestampStage Stage, uint64* Target);

	/** Call after every draw encoded on the render encoder, including draws issued directly on GetRenderCommandEncoder(). */
	void MarkRenderEncoderDrawn()
	{
		bRenderEncoderHasDraws = true;
	}

	bool IsParallelRenderCommandEncoderActive(void) const
	{
		// Metal 4 implements parallel render passes via suspend/resume chains, not a distinct
		// parallel render command encoder, so there is never a separate parallel encoder active.
		return false;
	}

	bool IsRenderCommandEncoderActive(void) const
	{
		return RenderCommandEncoder.get() != nullptr && !bRenderEncoderParked;
	}

	bool IsComputeCommandEncoderActive(void) const	
	{
		return ComputeCommandEncoder.get() != nullptr;
	}

	// Metal 4 runs blit and acceleration-structure work on the unified compute encoder, so these predicates intentionally alias the compute check.
	bool IsBlitCommandEncoderActive(void) const
	{
		return ComputeCommandEncoder.get() != nullptr;
	}

#if METAL_RHI_RAYTRACING
	bool IsAccelerationStructureCommandEncoderActive(void) const	
	{
		return ComputeCommandEncoder.get() != nullptr;
	}
#endif // METAL_RHI_RAYTRACING

	// Excludes a parked render encoder (still open in Metal). Encoder begins and EndCommandBuffer close it;
	// CB-level commands must test RenderCommandEncoder instead.
	bool IsAnyCommandEncoderActive(void) const
	{
		return IsRenderCommandEncoderActive() ||
				IsComputeCommandEncoderActive() ||
#if METAL_RHI_RAYTRACING
				IsAccelerationStructureCommandEncoderActive() ||
#endif
				IsBlitCommandEncoderActive();
	}

	bool IsRenderPassDescriptorValid(void) const
	{
		return RenderPassDesc4 != nullptr;
	}

	MTL4::RenderPassDescriptor* GetRenderPassDescriptor4(void) const { return RenderPassDesc4; }

	MTL::RenderCommandEncoder* GetRenderCommandEncoder(void);
	MTL::ComputeCommandEncoder* GetComputeCommandEncoder(void);
	MTL::BlitCommandEncoder* GetBlitCommandEncoder(void);

#if METAL_RHI_RAYTRACING
	MTL::AccelerationStructureCommandEncoder* GetAccelerationStructureCommandEncoder(void);
#endif // METAL_RHI_RAYTRACING

	MTLParallelRenderCommandEncoderPtr BeginParallelRenderCommandEncoding();
	void BeginRenderCommandEncoding();
	void BeginRenderCommandEncoding(MTL::RenderPassDescriptor* RenderPassDesc, MTLParallelRenderCommandEncoderPtr ParallelEncoder);
	void BeginRenderCommandEncoding(MTL4::RenderPassDescriptor* RenderPassDesc, MTLParallelRenderCommandEncoderPtr ParallelEncoder);

	void BeginRenderCommandEncoding(MTL4::RenderPassDescriptor* RenderPassDesc, EMetal4RenderEncoderChainPosition ChainPos);

	void BeginComputeCommandEncoding(MTL::DispatchType Type = MTL::DispatchTypeSerial);

#if METAL_RHI_RAYTRACING
	void BeginAccelerationStructureCommandEncoding(void);
#endif // METAL_RHI_RAYTRACING

	void BeginBlitCommandEncoding();

	// bParkRenderEncoder: finish a standalone render encoder's bookkeeping but defer endEncoding() until the
	// next encoder is created or the command buffer ends, so RHIBeginTransitions can still barrier on it.
	// A parked encoder is still open in Metal: CB-level commands must test RenderCommandEncoder, not IsRenderCommandEncoderActive().
	void EndEncoding(bool bParkRenderEncoder = false);

	// Producer barrier for RHIBeginTransitions, on the open compute encoder or the (parked) render encoder.
	void EmitBeginTransitionProducerBarrier(MTL::Stages AfterStages, MTL::Stages BeforeQueueStages, bool bResourceAlias = false);

	// Gates later encoders' BeforeQueueStages on all prior work. The barrier covers prior encoders,
	// so any open encoder, parked render included, can host it.
	void EmitQueueWideProducerBarrier(MTL::Stages BeforeQueueStages);

	// Unlike IsAnyCommandEncoderActive(), counts a parked render encoder: it can still host barriers.
	bool HasOpenEncoder() const { return RenderCommandEncoder.get() != nullptr || ComputeCommandEncoder.get() != nullptr; }

	void InsertDebugSignpost(NS::String* String);
	void PushDebugGroup(NS::String* String);
	void PopDebugGroup(void);

	void SetRenderPassDescriptor(MTL::RenderPassDescriptor* RenderPass);
	void SetRenderPassDescriptor(MTL4::RenderPassDescriptor* RenderPass);
	void SetRenderPipelineState(FMetalShaderPipeline* const PipelineState)
	{
		check(IsRenderCommandEncoderActive());
		METAL_TRACE_PIPELINE(CommandBuffer, SetRenderPipelineState, (uint64)(uintptr_t)PipelineState);
		RenderCommandEncoder->setRenderPipelineState(PipelineState->RenderPipelineState.get());
	}
	void SetViewport(MTL::Viewport const Viewport[], uint32 NumActive);
	void SetFrontFacingWinding(MTL::Winding const FrontFacingWinding)
	{
		check(IsRenderCommandEncoderActive());
		METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetFrontFacingWinding);
		RenderCommandEncoder->setFrontFacingWinding(FrontFacingWinding);
	}
	void SetCullMode(MTL::CullMode const CullMode)
	{
		check(IsRenderCommandEncoderActive());
		METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetCullMode);
		RenderCommandEncoder->setCullMode(CullMode);
	}
	void SetDepthBias(float const DepthBias, float const SlopeScale, float const Clamp)
	{
		check(IsRenderCommandEncoderActive());
		METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetDepthBias);
		RenderCommandEncoder->setDepthBias(DepthBias, SlopeScale, Clamp);
	}
	void SetScissorRect(MTL::ScissorRect const Rect[], uint32 NumActive);
	void SetTriangleFillMode(MTL::TriangleFillMode const FillMode)
	{
		check(IsRenderCommandEncoderActive());
		METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetTriangleFillMode);
		RenderCommandEncoder->setTriangleFillMode(FillMode);
	}
	void SetDepthClipMode(MTL::DepthClipMode DepthClipMode)
	{
		check(IsRenderCommandEncoderActive());
		METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetDepthClipMode);
		RenderCommandEncoder->setDepthClipMode(DepthClipMode);
	}
	void SetBlendColor(float const Red, float const Green, float const Blue, float const Alpha)
	{
		check(IsRenderCommandEncoderActive());
		METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetBlendColor);
		RenderCommandEncoder->setBlendColor(Red, Green, Blue, Alpha);
	}
	
	void SetDepthStencilState(MTL::DepthStencilState* DepthStencilState);
	void SetStencilReferenceValue(uint32 const ReferenceValue)
	{
		check(IsRenderCommandEncoderActive());
		METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetStencilReferenceValue);
		RenderCommandEncoder->setStencilReferenceValue(ReferenceValue);
	}
	void SetVisibilityResultMode(MTL::VisibilityResultMode const Mode, NS::UInteger const Offset)
	{
		check(IsRenderCommandEncoderActive());
		METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetVisibilityResultMode);
		RenderCommandEncoder->setVisibilityResultMode(Mode, Offset);
	}

#if METAL_RHI_RAYTRACING
	void SetShaderAccelerationStructure(MTL::FunctionType const FunctionType, MTLAccelerationStructurePtr AccelerationStructure, NS::UInteger const Index);
#endif // METAL_RHI_RAYTRACING

	void SetShaderBuffer(MTL::FunctionType const FunctionType, const FMetalBufferPtr& Buffer, NS::UInteger const Offset,
						 NS::UInteger const Length, NS::UInteger const Index, MTL::ResourceUsage const Usage,
						 EPixelFormat const Format = PF_Unknown, NS::UInteger const ElementRowPitch = 0,
						 // Ignored on Metal 4; the parameter stays because CommitResourceTable<TEnc> shares this call shape with FMetal3CommandEncoder.
						 const TArray<TTuple<MTL::Resource*, MTL::ResourceUsage>>& ReferencedResources = {});
	
	void SetShaderData(MTL::FunctionType const FunctionType, FMetalBufferData* Data, NS::UInteger const Offset,
					   NS::UInteger const Index, EPixelFormat const Format = PF_Unknown, NS::UInteger const ElementRowPitch = 0);
	void SetShaderBytes(MTL::FunctionType const FunctionType, uint8 const* Bytes, NS::UInteger const Length, NS::UInteger const Index);

	void SetShaderTexture(MTL::FunctionType const FunctionType, MTL::Texture* Texture, NS::UInteger const Index, MTL::ResourceUsage const Usage);
	void SetShaderSamplerState(MTL::FunctionType const FunctionType, MTL::SamplerState* Sampler, NS::UInteger const Index);
	void SetShaderSideTable(MTL::FunctionType const FunctionType, NS::UInteger const Index)
	{
		METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetShaderSideTable);
		if (Index < ML_MaxBuffers)
		{
			SetShaderData(FunctionType, ShaderBuffers[uint32(FunctionType)].SideTable, 0, Index);
		}
	}
	void UseIndirectArgumentResource(MTL::Texture* Texture, MTL::ResourceUsage const Usage);
	void UseIndirectArgumentResource(FMetalBufferPtr Buffer, MTL::ResourceUsage const Usage);
	void CommitArgumentTables();
	
	void SetIntraPassBarrier(MTL::Stages BeforeStage, MTL::Stages AfterStage, bool bResourceAlias = false);
	void EmitProducerBarrier(MTL::Stages BeforeStage, MTL::Stages AfterStage, bool bResourceAlias = false);
	void EmitConsumerBarrier(MTL::Stages BeforeStage, MTL::Stages AfterStage, bool bResourceAlias = false);
	// Consumer barrier for the open encoder only: stages it can't host are dropped, not deferred.
	void EmitConsumerBarrierForOpenEncoder(MTL::Stages AfterQueueStages, MTL::Stages BeforeStages);
	void FlushBarriers(bool bResetAfterFlush = true);

	// Producer barrier for internal blit-stage ops (fill/copy): orders later encoders only. Same-encoder
	// consumers rely on their RHI transition (CopyDest/CopySrc map to StageBlit); ops no transition
	// models add their own intra barrier.
	void EmitBlitWorkBarriers();

	void DrawPrimitives(MTL::PrimitiveType PrimitiveType, uint64 VertexStart, uint64 VertexCount, uint64 InstanceCount, uint64 BaseInstance, bool bBindless);
	void DrawPrimitivesIndirect(MTL::PrimitiveType PrimitiveType, FMetalBufferPtr IndirectBuffer, uint64 IndirectBufferOffset, bool bBindless);
#if PLATFORM_SUPPORTS_MESH_SHADERS
	/** Mesh and object stage bindings must be set through SetShaderBytes/SetShaderBuffer beforehand; this commits the argument tables. */
	void DrawMeshThreadgroups(MTL::Size ThreadgroupsPerGrid, MTL::Size ThreadsPerObjectThreadgroup, MTL::Size ThreadsPerMeshThreadgroup);
	void DrawMeshThreadgroupsIndirect(const FMetalBufferPtr& IndirectBuffer, uint64 IndirectBufferOffset, MTL::Size ThreadsPerObjectThreadgroup, MTL::Size ThreadsPerMeshThreadgroup);
#endif
	void DrawIndexedPrimitives(MTL::PrimitiveType PrimitiveType, uint64 IndexCount, MTL::IndexType IndexType,
							   FMetalBufferPtr IndexBuffer, uint64 IndexBufferOffset, uint64 InstanceCount,
							   int64 BaseVertex, uint64 BaseInstance, bool bBindless);
	
	void DrawIndexedPrimitivesIndirect(MTL::PrimitiveType PrimitiveType, MTL::IndexType IndexType, FMetalBufferPtr IndexBuffer,
									   FMetalBufferPtr IndirectBuffer, uint64 IndirectBufferOffset, bool bBindless);

	void SetComputePipelineState(FMetalShaderPipelinePtr State)
	{
		check(ComputeCommandEncoder);
		METAL_TRACE_PIPELINE(CommandBuffer, SetComputePipelineState, (uint64)(uintptr_t)State.Get());
		ComputeCommandEncoder->setComputePipelineState(State->ComputePipelineState.get());
	}
	void SetComputePipelineState(MTL::ComputePipelineState* State)
	{
		check(ComputeCommandEncoder);
		METAL_TRACE_PIPELINE(CommandBuffer, SetComputePipelineState, (uint64)(uintptr_t)State);
		if (State)
		{
			ComputeCommandEncoder->setComputePipelineState(State);
		}
	}

	void UseResource(MTL::Resource* Resource, MTL::ResourceUsage const Usage);
	void UseResources(TArray<MTL::Resource*> const& Resources, MTL::ResourceUsage const Usage, MTL::RenderStages RenderStages = 0);
	void UseHeaps(TArray<MTL::Heap*> const& Heaps, const MTL::FunctionType Function);

	void FillBuffer(MTL::Buffer* Buffer, NS::Range Range, uint8 Value);
	void CopyFromTextureToBuffer(MTL::Texture* Texture, uint32 SourceSlice, uint32 SourceLevel, MTL::Origin SourceOrigin, MTL::Size SourceSize, FMetalBufferPtr DestBuffer, uint32 DestOffset, uint32 DestBytesPerRow, uint32 DestBytesPerImage, MTL::BlitOption Options);
	void CopyFromBufferToTexture(FMetalBufferPtr SourceBuffer, uint32 SourceOffset, uint32 SourceBytesPerRow, uint32 SourceBytesPerImage, MTL::Size SourceSize, MTL::Texture* DestTexture, uint32 DestSlice, uint32 DestLevel, MTL::Origin DestOrigin, MTL::BlitOption Options);
	void CopyFromTextureToTexture(MTL::Texture* SourceTexture, uint32 SourceSlice, uint32 SourceLevel, MTL::Origin SourceOrigin, MTL::Size SourceSize, MTL::Texture* DestTexture, uint32 DestSlice, uint32 DestLevel, MTL::Origin DestOrigin);
	void CopyFromTextureToTexture(MTL::Texture* SourceTexture, MTL::Texture* DestTexture);
	void CopyFromBufferToBuffer(FMetalBufferPtr SourceBuffer, NS::UInteger SourceOffset, FMetalBufferPtr DestBuffer, NS::UInteger DestOffset, NS::UInteger Size);

#if METAL_RHI_RAYTRACING

	void BuildAccelerationStructure(MTL::AccelerationStructure* AccelerationStructure, MTL::AccelerationStructureDescriptor* Descriptor, MTL::Buffer* ScratchBuffer, NS::UInteger ScratchBufferOffset);
	void RefitAccelerationStructure(MTL::AccelerationStructure* SourceAccelerationStructure, MTL::AccelerationStructureDescriptor* Descriptor, MTL::AccelerationStructure* DestinationAccelerationStructure, MTL::Buffer* ScratchBuffer, NS::UInteger ScratchBufferOffset);
	void WriteCompactedAccelerationStructureSize(MTL::AccelerationStructure* AccelerationStructure, MTL::Buffer* Buffer, NS::UInteger Offset);
	void CopyAndCompactAccelerationStructure(MTL::AccelerationStructure* SourceAccelerationStructure, MTL::AccelerationStructure* DestinationAccelerationStructure);
	void CopyAccelerationStructure(MTL::AccelerationStructure* SourceAccelerationStructure, MTL::AccelerationStructure* DestinationAccelerationStructure);

	void BuildAccelerationStructureMTL4(MTL::AccelerationStructure* AccelerationStructure, MTL4::AccelerationStructureDescriptor* Descriptor, MTL::Buffer* ScratchBuffer, NS::UInteger ScratchBufferOffset);
	void RefitAccelerationStructureMTL4(MTL::AccelerationStructure* SourceAccelerationStructure, MTL4::AccelerationStructureDescriptor* Descriptor, MTL::AccelerationStructure* DestinationAccelerationStructure, MTL::Buffer* ScratchBuffer, NS::UInteger ScratchBufferOffset);

#endif // METAL_RHI_RAYTRACING

private:
	MTL4ArgumentTablePtr& AllocateArgumentTable(MTL::FunctionType FunctionType);

	void SetShaderBufferInternal(MTL::FunctionType Function, const FMetalBufferPtr& Buffer, uint32 Offset, uint32 Index);

	void EnsureComputeEncoderForBlit();

	// afterEncoderStages = producer stages that already ran; beforeEncoderStages = consumer stages that must wait
	void BarrierAfterEncoderStages(MTL::Stages AfterEncoderStages, MTL::Stages BeforeEncoderStages, MTL4::VisibilityOptions Visibility);
	// afterQueueStages = producer stages in previous passes; beforeStages = consumer stages in THIS pass that must wait
	void BarrierAfterQueueStages(MTL::Stages AfterQueueStages, MTL::Stages BeforeStages, MTL4::VisibilityOptions Visibility);
	// afterStages = producer stages of all prior work, this and earlier encoders; beforeQueueStages = consumer stages queue-wide that must wait
	void BarrierAfterStages(MTL::Stages AfterStages, MTL::Stages BeforeQueueStages, MTL4::VisibilityOptions Visibility);

	// Replay any pending consumer barrier on the now-active encoder. Called from the
	// Begin*CommandEncoding sites after the new encoder is installed. See PendingConsumerBarrier.
	void FlushPendingConsumerBarrier();

	void EmitImplicitSharedAttachmentBarrier();

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	enum class EForceFullBarriersMode : int32
	{
		Off                          = 0,
		SaturateEncoderOnly          = 1,   // BarrierAfterEncoderStages + SetIntraPassBarrier (intra-encoder axis)
		SaturateQueueOnly            = 2,   // BarrierAfterQueueStages (cross-encoder consumer axis)
		SaturateStagesOnly           = 3,   // BarrierAfterStages (cross-encoder producer axis)
		SaturateAllAxes              = 4,   // modes 1+2+3 combined
		SaturateAllPlusPreDraw       = 5,   // mode 4 + full intra-encoder barrier before every draw
		SaturateAllPlusEncoderBegin  = 6,   // mode 5 + full queue-stage barrier at every encoder begin
		SaturateIntraAndConsumer     = 7,   // modes 1+2 (intra + cross-encoder consumer)
		SaturateIntraAndProducer     = 8,   // modes 1+3 (intra + cross-encoder producer)
		SaturateConsumerAndProducer  = 9,   // modes 2+3 (cross-encoder consumer + producer)
	};

	EForceFullBarriersMode GetForceFullBarriersMode() const;

	bool IsIntraEncoderAxisSaturated() const;
	bool IsCrossEncoderConsumerAxisSaturated() const;
	bool IsCrossEncoderProducerAxisSaturated() const;
	MTL::Stages GetActiveEncoderProducerStages() const;
	MTL::Stages GetActiveEncoderConsumerStages() const;
	void DebugSaturateBarriersBeforeDraw();
	void DebugSaturateBarriersAtEncoderBegin();
#endif

private:
	FMetal4CommandQueue& CommandQueue;

	MTL4::CommandBuffer* Metal4CommandBuffer = nullptr;

	// Metal 4 render pass descriptor (non-owning; caller manages lifetime for the standard begin paths).
	MTL4::RenderPassDescriptor* RenderPassDesc4 = nullptr;

	// Owned descriptor copy for chain-aware encoder begin (suspend/resume parallel pass).	 
	NS::SharedPtr<MTL4::RenderPassDescriptor> OwnedRenderPassDesc;

	// Chain position for the currently-open render encoder. 
	EMetal4RenderEncoderChainPosition CurrentChainPosition = EMetal4RenderEncoderChainPosition::Standalone;

	MTL4RenderCommandEncoderPtr RenderCommandEncoder = nullptr;

	// Render encoder ended from the RHI's point of view (hidden from IsRenderCommandEncoderActive);
	// only endEncoding() is outstanding. See EndEncoding(bParkRenderEncoder).
	bool bRenderEncoderParked = false;

	// Picks the render-stage timestamp: a Fragment write on an encoder with no draws is never
	// written (reads back 0), and a Vertex write after draws lands before earlier Fragment writes.
	bool bRenderEncoderHasDraws = false;

	// A timestamp taken with no encoder open borrows an encoder edge instead of a CB-level write,
	// which would run as its own GPU pass: begins wait for the next encoder's start, ends take the
	// previous encoder's end.
	TArray<int32, TInlineAllocator<8>> PendingPlaceholders;
	int32 LastEncoderEndAnchor = INDEX_NONE;
	// Writes a timestamp on the open encoder and returns its query index, or INDEX_NONE if none was written.
	int32 WriteEncoderTimestamp(uint64* Target = nullptr);
	void WriteEncoderBeginAnchor();
	void WriteEncoderEndAnchor();
	void CloseParkedRenderEncoder();
	MTL4ComputeCommandEncoderPtr ComputeCommandEncoder = nullptr;

	// Per-stage argument tables. Indexed by uint32(FunctionType). 
	MTL4ArgumentTablePtr ArgumentTables[int(MTL::FunctionTypeObject) + 1];

	FMetal4BarrierData IntraPassBarrier;

	// Consumer-barrier requests that arrived between encoders. EndResourceTransitions runs in the
	// producer's epilogue, after EndEncoding() but before the next encoder begins
	struct FMetal4PendingConsumerBarrier
	{
		MTL::Stages             AfterStages  = 0;
		MTL::Stages             BeforeStages = 0;
		MTL4::VisibilityOptions Visibility   = MTL4::VisibilityOptionNone;
		bool                    bPending     = false;
	};
	FMetal4PendingConsumerBarrier PendingConsumerBarrier;

	// Last barrier of each type on the active encoder (render or compute), cleared by any command, used to drop redundant re-emits (r.Metal4.BatchBarriers).
	struct FMetal4BatchedBarrier
	{
		MTL::Stages             AfterStages  = 0;
		MTL::Stages             BeforeStages = 0;
		MTL4::VisibilityOptions Visibility   = MTL4::VisibilityOptionNone;
		bool                    bValid       = false;
	};

	enum class EMetal4BatchedBarrierType : uint8
	{
		AfterEncoder,
		AfterQueue,
		AfterStages,
		Count
	};

	FMetal4BatchedBarrier LastBarrier[static_cast<int32>(EMetal4BatchedBarrierType::Count)];

	void InvalidateBatchedBarriers()
	{
		for (FMetal4BatchedBarrier& Barrier : LastBarrier)
		{
			Barrier.bValid = false;
		}
	}

	// True if a barrier of this type/masks should be emitted, false if subsumed by the last one on the
	// active encoder. Records it as the new last barrier when returning true. Shared by render and compute.
	bool ShouldEmitBatchedBarrier(EMetal4BatchedBarrierType BarrierType, MTL::Stages AfterStages, MTL::Stages BeforeStages, MTL4::VisibilityOptions Visibility);

	void EmitBatchedComputeBarrier(EMetal4BatchedBarrierType BarrierType, MTL::Stages AfterStages, MTL::Stages BeforeStages, MTL4::VisibilityOptions Visibility);
};
