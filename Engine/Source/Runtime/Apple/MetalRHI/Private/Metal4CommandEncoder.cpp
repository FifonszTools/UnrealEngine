// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	Metal4CommandEncoder.cpp: Metal 4 Command Encoder Implementation.

=============================================================================*/

#include "Metal4CommandEncoder.h"
#include "Apple/ScopeAutoreleasePool.h"
#include "MetalDynamicRHI.h"
#include "MetalCommandBuffer.h"
#include "MetalCommandQueue.h"
#include "MetalDevice.h"
#include "MetalProfiler.h"

#if METAL_RHI_RAYTRACING
#include "Metal/MTL4AccelerationStructure.hpp"
#endif

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
static TAutoConsoleVariable<int32> CVarMetal4ForceFullBarriers(
	TEXT("r.Metal4.ForceFullBarriers"),
	0,
	TEXT("Debugging aid for Metal 4 sync issues. Forces conservative barriers to bisect ")
	TEXT("whether a rendering bug is caused by missing or too-narrow synchronization.\n")
	TEXT("  0: Off (default)\n")
	TEXT("  1: Saturate BarrierAfterEncoderStages + SetIntraPassBarrier args only ")
	TEXT("(intra-encoder axis).\n")
	TEXT("  2: Saturate BarrierAfterQueueStages args only (cross-encoder consumer axis).\n")
	TEXT("  3: Saturate BarrierAfterStages args only (cross-encoder producer axis).\n")
	TEXT("  4: Modes 1+2+3 combined — widen every BarrierAfter*/SetIntraPassBarrier call to ")
	TEXT("saturate producer & consumer stage masks for the active encoder.\n")
	TEXT("  5: Mode 4 + emit a full intra-encoder barrier before every draw call.\n")
	TEXT("  6: Mode 5 + emit a full queue-stage barrier at the start of every encoder.\n")
	TEXT("  7: Modes 1+2 (intra + cross-encoder consumer).\n")
	TEXT("  8: Modes 1+3 (intra + cross-encoder producer).\n")
	TEXT("  9: Modes 2+3 (cross-encoder consumer + producer)."),
	ECVF_RenderThreadSafe);
#endif

static TAutoConsoleVariable<bool> CVarMetal4PreciseTimestamps(
	TEXT("r.Metal4.PreciseTimestamps"),
	false,
	TEXT("Use precise GPU timestamp granularity for Metal 4 breadcrumb/encoder timings. ")
	TEXT("More accurate per-scope values, but the system may split render passes on TBDR hardware, distorting both performance and the measurement. (default: false)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<bool> CVarMetal4BatchBarriers(
	TEXT("r.Metal4.BatchBarriers"),
	true,
	TEXT("Suppress redundant or subsumed consecutive Metal 4 compute-encoder barriers since the last command (default: true)."),
	ECVF_RenderThreadSafe);

// Instruments shows encoder labels but not debug groups, so name encoders after their pass like Metal 3 does.
static void SetEncoderPassLabel(MTL4::CommandEncoder* Encoder, const TCHAR* EncoderKind, const TArray<NS::String*>& DebugGroups)
{
	if (GetEmitDrawEvents())
	{
		// Callers may have no autorelease pool for the temporary label string.
		MTL_SCOPED_AUTORELEASE_POOL;
		const FString PassName = DebugGroups.Num() > 0 ? NSStringToFString(DebugGroups.Last()) : FString(TEXT("InitialPass"));
		Encoder->setLabel(FStringToNSString(FString::Printf(TEXT("%s: %s"), EncoderKind, *PassName)));
	}
}

FMetal4CommandEncoder::FMetal4CommandEncoder(FMetalDevice& InDevice, FMetal4CommandQueue& InCommandQueue)
	: FMetalEncoderCommon(InDevice)
	, CommandQueue(InCommandQueue)
{
	UE_LOGF(LogMetal, Verbose, "FMetal4CommandEncoder created");
}

FMetal4CommandEncoder::~FMetal4CommandEncoder()
{
	Release();
}

void FMetal4CommandEncoder::Release(void)
{
	if (RenderCommandEncoder)
	{
		RenderCommandEncoder->endEncoding();
		RenderCommandEncoder = nullptr;
		bRenderEncoderParked = false;
	}

	if (ComputeCommandEncoder)
	{
		ComputeCommandEncoder->endEncoding();
		ComputeCommandEncoder = nullptr;
	}

	// Borrowed from FMetalCommandBuffer, which owns the reference — clear without releasing.
	Metal4CommandBuffer = nullptr;

	for (MTL4ArgumentTablePtr& Table : ArgumentTables)
	{
		if (Table)
		{
			FMetalDynamicRHI::Get().DeferredDelete([InDevice = &Device, InArgumentTable = MoveTemp(Table)](){
				InDevice->GetArgumentTablePool()->FreeArgumentTable(InArgumentTable);
			});
			Table = nullptr;
		}
	}

	check(!IsRenderCommandEncoderActive());
	check(!IsComputeCommandEncoderActive());
	check(!IsBlitCommandEncoderActive());
#if METAL_RHI_RAYTRACING
	check(!IsAccelerationStructureCommandEncoderActive());
#endif
	ReleaseDebugGroups();
	ReleaseShaderBuffers();
}

void FMetal4CommandEncoder::Reset(void)
{
	check(!bRenderEncoderParked);
	check(!IsRenderCommandEncoderActive());
	check(!IsComputeCommandEncoderActive());
	check(!IsBlitCommandEncoderActive());
#if METAL_RHI_RAYTRACING
	check(!IsAccelerationStructureCommandEncoderActive());
#endif
	ResetStoreActions();
	ResetShaderBuffers();
	ReleaseDebugGroups();

	RenderPassDesc4 = nullptr;

	// Clear any stale accumulator state (producer / consumer barriers emit immediately)
	IntraPassBarrier = FMetal4BarrierData();

	// A pending consumer barrier must not survive command-buffer recycling — the producer it
	// referenced lived on the previous command buffer's encoders, which are no longer reachable.
	PendingConsumerBarrier = FMetal4PendingConsumerBarrier{};

	for (MTL4ArgumentTablePtr& Table : ArgumentTables)
	{
		if (Table)
		{
			FMetalDynamicRHI::Get().DeferredDelete([InDevice = &Device, InArgumentTable = MoveTemp(Table)](){
				InDevice->GetArgumentTablePool()->FreeArgumentTable(InArgumentTable);
			});
			Table = nullptr;
		}
	}
}

void FMetal4CommandEncoder::ResetLive(void)
{
}

void FMetal4CommandEncoder::StartCommandBuffer(void)
{
	check(CommandBuffer == nullptr);
	check(!Metal4CommandBuffer);

	CommandBuffer = CommandQueue.CreateCommandBuffer();
	check(CommandBuffer);
	check(CommandBuffer->IsMetal4());

	Metal4CommandBuffer = CommandBuffer->GetMTL4CmdBuffer();
	check(Metal4CommandBuffer);

	EncoderNum = 0;

	PendingPlaceholders.Reset();
	LastEncoderEndAnchor = INDEX_NONE;
}

void FMetal4CommandEncoder::EndCommandBuffer(IRHICommandContext* Context)
{
	check(CommandBuffer);
	check(Metal4CommandBuffer);

	if (IsAnyCommandEncoderActive())
	{
		EndEncoding();
	}
	CloseParkedRenderEncoder();

	// Placeholders with no later encoder ran no GPU work after them; the last encoder's end is their time.
	if (LastEncoderEndAnchor != INDEX_NONE)
	{
		for (int32 PlaceholderIndex : PendingPlaceholders)
		{
			CommandBuffer->SetTimestampQueryAlias(PlaceholderIndex, LastEncoderEndAnchor);
		}
	}
	PendingPlaceholders.Reset();

	RingBuffer.Commit(CommandBuffer);

	// Ends and parks the allocator for this thread's next command buffer.
	CommandBuffer->EndMetal4CommandBuffer();

	CommandBuffer = nullptr;
	Metal4CommandBuffer = nullptr;
}

void FMetal4CommandEncoder::WriteTimestamp(EMetal4TimestampStage Stage, uint64* Target)
{
	if (!Device.GetTimestampPool() || !CommandBuffer || !Metal4CommandBuffer || !Target)
	{
		return;
	}

	if (RenderCommandEncoder || ComputeCommandEncoder)
	{
		if (WriteEncoderTimestamp(Target) == INDEX_NONE)
		{
			CommandBuffer->AddTimestampQuery({nullptr, FMetal4TimestampQuery::NoSource, Target});
		}
		return;
	}

	const int32 PlaceholderIndex = CommandBuffer->AddTimestampQuery({nullptr, FMetal4TimestampQuery::NoSource, Target});
	if (Stage == EMetal4TimestampStage::Bottom && LastEncoderEndAnchor != INDEX_NONE)
	{
		// An end takes the previous encoder's end. If its scope began since that encoder, the begin is the innermost
		// pending placeholder and shares that time: the scope ran no GPU work.
		CommandBuffer->SetTimestampQueryAlias(PlaceholderIndex, LastEncoderEndAnchor);
		if (PendingPlaceholders.Num() > 0)
		{
			CommandBuffer->SetTimestampQueryAlias(PendingPlaceholders.Pop(EAllowShrinking::No), LastEncoderEndAnchor);
		}
	}
	else
	{
		// Begins, and ends before any encoder in this CB, wait for the next encoder's start.
		PendingPlaceholders.Add(PlaceholderIndex);
	}
}

int32 FMetal4CommandEncoder::WriteEncoderTimestamp(uint64* Target)
{
	FMetal4TimestampPool* Pool = Device.GetTimestampPool();
	if (!Pool || (!RenderCommandEncoder && !ComputeCommandEncoder))
	{
		return INDEX_NONE;
	}

	MTL4::CounterHeap* Heap = nullptr;
	uint32 Index = 0;
	if (!Pool->ReserveTimestamp(Heap, Index))
	{
		return INDEX_NONE;
	}

	const MTL4::TimestampGranularity Granularity = CVarMetal4PreciseTimestamps.GetValueOnAnyThread()
		? MTL4::TimestampGranularityPrecise
		: MTL4::TimestampGranularityRelaxed;

	// A parked render encoder is still open, so it takes the write (CB-level writes are illegal while it is).
	if (RenderCommandEncoder)
	{
		// Stage-agnostic on render encoders; see bRenderEncoderHasDraws.
		const MTL::RenderStages RenderStage = bRenderEncoderHasDraws ? MTL::RenderStageFragment : MTL::RenderStageVertex;
		RenderCommandEncoder->writeTimestamp(Granularity, RenderStage, Heap, Index);
	}
	else
	{
		ComputeCommandEncoder->writeTimestamp(Granularity, Heap, Index);
	}

	return CommandBuffer->AddTimestampQuery({Heap, Index, Target});
}

void FMetal4CommandEncoder::WriteEncoderBeginAnchor()
{
	if (PendingPlaceholders.Num() == 0)
	{
		return;
	}

	const int32 Anchor = WriteEncoderTimestamp();
	if (Anchor != INDEX_NONE)
	{
		for (int32 PlaceholderIndex : PendingPlaceholders)
		{
			CommandBuffer->SetTimestampQueryAlias(PlaceholderIndex, Anchor);
		}
		PendingPlaceholders.Reset();
	}
}

void FMetal4CommandEncoder::WriteEncoderEndAnchor()
{
	const int32 Anchor = WriteEncoderTimestamp();
	if (Anchor != INDEX_NONE)
	{
		LastEncoderEndAnchor = Anchor;
	}
}

MTL::RenderCommandEncoder* FMetal4CommandEncoder::GetRenderCommandEncoder(void)
{
	return IsRenderCommandEncoderActive() ? reinterpret_cast<MTL::RenderCommandEncoder*>(RenderCommandEncoder.get()) : nullptr;
}

MTL::ComputeCommandEncoder* FMetal4CommandEncoder::GetComputeCommandEncoder(void)
{
	// Metal 4 has a unified compute encoder — compute, blit, and AS work share the same encoder
	return reinterpret_cast<MTL::ComputeCommandEncoder*>(ComputeCommandEncoder.get());
}

MTL::BlitCommandEncoder* FMetal4CommandEncoder::GetBlitCommandEncoder(void)
{
	UE_LOGF(LogMetal, Fatal, "Metal 4 does not have separate blit encoder - use compute encoder");
	return nullptr;
}

#if METAL_RHI_RAYTRACING
MTL::AccelerationStructureCommandEncoder* FMetal4CommandEncoder::GetAccelerationStructureCommandEncoder(void)
{
	UE_LOGF(LogMetal, Fatal, "Metal 4 does not have separate AS encoder - use compute encoder");
	return nullptr;
}
#endif // METAL_RHI_RAYTRACING

void FMetal4CommandEncoder::BeginRenderCommandEncoding()
{
	CloseParkedRenderEncoder();
	check(RenderPassDesc4);
	check(Metal4CommandBuffer);
	check(!IsRenderCommandEncoderActive());
	check(!ComputeCommandEncoder);

	RenderCommandEncoder = NS::RetainPtr(Metal4CommandBuffer->renderCommandEncoder(RenderPassDesc4));
	bRenderEncoderHasDraws = false;
	check(IsRenderCommandEncoderActive());
	WriteEncoderBeginAnchor();

	for (NS::String* Group : DebugGroups)
	{
		RenderCommandEncoder->pushDebugGroup(Group);
	}
	SetEncoderPassLabel(RenderCommandEncoder.get(), TEXT("RenderEncoder"), DebugGroups);

	EncoderNum++;

	// Trace encoder begin (top debug group as label)
	METAL_TRACE_BEGIN_ENCODER(CommandBuffer, Render, DebugGroups.Num() > 0 ? *NSStringToFString(DebugGroups.Last()) : TEXT("RenderPass"));

	// Replay any consumer barrier that was deferred while no encoder was active
	// (e.g. an RTV → SRV transition recorded between passes).
	FlushPendingConsumerBarrier();

	EmitImplicitSharedAttachmentBarrier();

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	DebugSaturateBarriersAtEncoderBegin();
#endif
}

MTLParallelRenderCommandEncoderPtr FMetal4CommandEncoder::BeginParallelRenderCommandEncoding()
{
	CloseParkedRenderEncoder();
	check(RenderPassDesc4);
	check(Metal4CommandBuffer);
	check(!IsRenderCommandEncoderActive());
	check(!ComputeCommandEncoder);

	RenderCommandEncoder = NS::RetainPtr(Metal4CommandBuffer->renderCommandEncoder(RenderPassDesc4));
	bRenderEncoderHasDraws = false;
	check(IsRenderCommandEncoderActive());
	WriteEncoderBeginAnchor();

	for (NS::String* Group : DebugGroups)
	{
		RenderCommandEncoder->pushDebugGroup(Group);
	}
	SetEncoderPassLabel(RenderCommandEncoder.get(), TEXT("RenderEncoder"), DebugGroups);

	EncoderNum++;

	METAL_TRACE_BEGIN_ENCODER(CommandBuffer, Render, DebugGroups.Num() > 0 ? *NSStringToFString(DebugGroups.Last()) : TEXT("ParallelRenderChild"));

	FlushPendingConsumerBarrier();

	EmitImplicitSharedAttachmentBarrier();

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	DebugSaturateBarriersAtEncoderBegin();
#endif

	return nullptr;
}

void FMetal4CommandEncoder::BeginRenderCommandEncoding(MTL::RenderPassDescriptor* InRenderPassDesc, MTLParallelRenderCommandEncoderPtr ParallelEncoder)
{
	UE_LOGF(LogMetal, Fatal, "BeginRenderCommandEncoding not implemented for Metal 4");
}

void FMetal4CommandEncoder::BeginRenderCommandEncoding(MTL4::RenderPassDescriptor* InRenderPassDesc, MTLParallelRenderCommandEncoderPtr ParallelEncoder)
{
	CloseParkedRenderEncoder();
	RenderPassDesc4 = InRenderPassDesc;
	check(Metal4CommandBuffer);
	check(!IsRenderCommandEncoderActive());
	check(!ComputeCommandEncoder);

	RenderCommandEncoder = NS::RetainPtr(Metal4CommandBuffer->renderCommandEncoder(RenderPassDesc4));
	bRenderEncoderHasDraws = false;
	check(IsRenderCommandEncoderActive());
	WriteEncoderBeginAnchor();

	for (NS::String* Group : DebugGroups)
	{
		RenderCommandEncoder->pushDebugGroup(Group);
	}
	SetEncoderPassLabel(RenderCommandEncoder.get(), TEXT("RenderEncoder"), DebugGroups);

	EncoderNum++;

	// Trace encoder begin (top debug group as label)
	METAL_TRACE_BEGIN_ENCODER(CommandBuffer, Render, DebugGroups.Num() > 0 ? *NSStringToFString(DebugGroups.Last()) : TEXT("ParallelRenderChild"));

	FlushPendingConsumerBarrier();

	EmitImplicitSharedAttachmentBarrier();

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	DebugSaturateBarriersAtEncoderBegin();
#endif
}

namespace
{
	MTL4::RenderEncoderOptions ToMTL4Options(EMetal4RenderEncoderChainPosition ChainPos)
	{
		switch (ChainPos)
		{
		case EMetal4RenderEncoderChainPosition::Standalone:
			return MTL4::RenderEncoderOptionNone;
		case EMetal4RenderEncoderChainPosition::Suspending:
			return MTL4::RenderEncoderOptionSuspending;
		case EMetal4RenderEncoderChainPosition::ResumingAndSuspending:
			return MTL4::RenderEncoderOptions(MTL4::RenderEncoderOptionResuming | MTL4::RenderEncoderOptionSuspending);
		case EMetal4RenderEncoderChainPosition::Resuming:
			return MTL4::RenderEncoderOptionResuming;
		}
		checkNoEntry();
		return MTL4::RenderEncoderOptionNone;
	}
}

void FMetal4CommandEncoder::BeginRenderCommandEncoding(MTL4::RenderPassDescriptor* InRenderPassDesc, EMetal4RenderEncoderChainPosition ChainPos)
{
	CloseParkedRenderEncoder();
	check(InRenderPassDesc);
	check(Metal4CommandBuffer);
	check(!IsRenderCommandEncoderActive());
	check(!ComputeCommandEncoder);

	// Clone the descriptor so the encoder owns its own copy.
	OwnedRenderPassDesc = NS::TransferPtr(InRenderPassDesc->copy());
	RenderPassDesc4 = OwnedRenderPassDesc.get();
	CurrentChainPosition = ChainPos;

	// Fix up attachment actions on the per-encoder descriptor copy for chain links; only the chain's closing encoder resolves.
	const bool bIsResumingSide = (ChainPos == EMetal4RenderEncoderChainPosition::Resuming
								  || ChainPos == EMetal4RenderEncoderChainPosition::ResumingAndSuspending);

	if (ChainPos == EMetal4RenderEncoderChainPosition::Suspending || ChainPos == EMetal4RenderEncoderChainPosition::ResumingAndSuspending)
	{
		MTL::RenderPassColorAttachmentDescriptorArray* ColorAttachments = RenderPassDesc4->colorAttachments();
		for (uint32 i = 0; i < MaxSimultaneousRenderTargets; ++i)
		{
			MTL::RenderPassColorAttachmentDescriptor* ColorAttachment = ColorAttachments->object(i);
			if (ColorAttachment->texture())
			{
				if (ColorAttachment->storeAction() == MTL::StoreActionUnknown)
				{
					ColorAttachment->setStoreAction(MTL::StoreActionStore);
					ColorAttachment->setResolveTexture(nullptr);
				}
				else if (ColorAttachment->resolveTexture())
				{
					// Memoryless attachments cannot store; their tile contents persist to the closing encoder.
					ColorAttachment->setStoreAction(ColorAttachment->texture()->storageMode() == MTL::StorageModeMemoryless ? MTL::StoreActionDontCare : MTL::StoreActionStore);
					ColorAttachment->setResolveTexture(nullptr);
				}
				// Memoryless attachments have no backing memory to Load from; keep their original action.
				if (bIsResumingSide && ColorAttachment->texture()->storageMode() != MTL::StorageModeMemoryless)
				{
					ColorAttachment->setLoadAction(MTL::LoadActionLoad);
				}
			}
		}

		if (RenderPassDesc4->depthAttachment()->texture())
		{
			if (RenderPassDesc4->depthAttachment()->storeAction() == MTL::StoreActionUnknown)
			{
				RenderPassDesc4->depthAttachment()->setStoreAction(MTL::StoreActionStore);
				RenderPassDesc4->depthAttachment()->setResolveTexture(nullptr);
			}
			else if (RenderPassDesc4->depthAttachment()->resolveTexture())
			{
				RenderPassDesc4->depthAttachment()->setStoreAction(RenderPassDesc4->depthAttachment()->texture()->storageMode() == MTL::StorageModeMemoryless ? MTL::StoreActionDontCare : MTL::StoreActionStore);
				RenderPassDesc4->depthAttachment()->setResolveTexture(nullptr);
			}
			if (bIsResumingSide && RenderPassDesc4->depthAttachment()->texture()->storageMode() != MTL::StorageModeMemoryless)
			{
				RenderPassDesc4->depthAttachment()->setLoadAction(MTL::LoadActionLoad);
			}
		}

		if (RenderPassDesc4->stencilAttachment()->texture())
		{
			if (RenderPassDesc4->stencilAttachment()->storeAction() == MTL::StoreActionUnknown)
			{
				RenderPassDesc4->stencilAttachment()->setStoreAction(MTL::StoreActionStore);
				RenderPassDesc4->stencilAttachment()->setResolveTexture(nullptr);
			}
			else if (RenderPassDesc4->stencilAttachment()->resolveTexture())
			{
				RenderPassDesc4->stencilAttachment()->setStoreAction(RenderPassDesc4->stencilAttachment()->texture()->storageMode() == MTL::StorageModeMemoryless ? MTL::StoreActionDontCare : MTL::StoreActionStore);
				RenderPassDesc4->stencilAttachment()->setResolveTexture(nullptr);
			}
			if (bIsResumingSide && RenderPassDesc4->stencilAttachment()->texture()->storageMode() != MTL::StorageModeMemoryless)
			{
				RenderPassDesc4->stencilAttachment()->setLoadAction(MTL::LoadActionLoad);
			}
		}
	}

	const MTL4::RenderEncoderOptions Options = ToMTL4Options(ChainPos);
	RenderCommandEncoder = NS::RetainPtr(Metal4CommandBuffer->renderCommandEncoder(RenderPassDesc4, Options));
	bRenderEncoderHasDraws = false;
	check(IsRenderCommandEncoderActive());
	WriteEncoderBeginAnchor();

	for (NS::String* Group : DebugGroups)
	{
		RenderCommandEncoder->pushDebugGroup(Group);
	}
	SetEncoderPassLabel(RenderCommandEncoder.get(), TEXT("RenderEncoder"), DebugGroups);

	EncoderNum++;

	// Trace encoder begin — use top debug group if available
	METAL_TRACE_BEGIN_ENCODER(CommandBuffer, Render, DebugGroups.Num() > 0 ? *NSStringToFString(DebugGroups.Last()) : TEXT("RenderPass"));

	FlushPendingConsumerBarrier();

	// Fence shared-attachment WAW the engine doesn't transition for (see helper for full rationale).
	EmitImplicitSharedAttachmentBarrier();

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	DebugSaturateBarriersAtEncoderBegin();
#endif
}

void FMetal4CommandEncoder::BeginComputeCommandEncoding(MTL::DispatchType Type)
{	
	check(!IsRenderCommandEncoderActive());

	// If compute encoder already active for blit/AS, just switch mode
	if (ComputeCommandEncoder)
	{
		return;
	}

	CloseParkedRenderEncoder();
	{
		// Blit callers may have no autorelease pool to release the encoder's initial reference.
		MTL_SCOPED_AUTORELEASE_POOL;
		ComputeCommandEncoder = NS::RetainPtr(Metal4CommandBuffer->computeCommandEncoder());
	}

	check(ComputeCommandEncoder);
	WriteEncoderBeginAnchor();

	// Fresh encoder: barriers cached for a prior encoder don't apply.
	InvalidateBatchedBarriers();

	for (NS::String* Group : DebugGroups)
	{
		ComputeCommandEncoder->pushDebugGroup(Group);
	}
	SetEncoderPassLabel(ComputeCommandEncoder.get(), TEXT("ComputeEncoder"), DebugGroups);

	EncoderNum++;

	// Trace encoder begin (top debug group as label)
	METAL_TRACE_BEGIN_ENCODER(CommandBuffer, Compute, DebugGroups.Num() > 0 ? *NSStringToFString(DebugGroups.Last()) : TEXT("Compute"));

	FlushPendingConsumerBarrier();

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	DebugSaturateBarriersAtEncoderBegin();
#endif
}

#if METAL_RHI_RAYTRACING
void FMetal4CommandEncoder::BeginAccelerationStructureCommandEncoding(void)
{
	// Metal 4 uses the unified compute encoder for AS operations — no mode flag needed.
	EnsureComputeEncoderForBlit();

	// Trace semantically as AS even though Metal 4 runs it on the compute encoder
	METAL_TRACE_BEGIN_ENCODER(CommandBuffer, AccelerationStructure, DebugGroups.Num() > 0 ? *NSStringToFString(DebugGroups.Last()) : TEXT("AccelerationStructure"));
}
#endif // METAL_RHI_RAYTRACING

void FMetal4CommandEncoder::BeginBlitCommandEncoding()
{
	// Metal 4 uses the unified compute encoder for blit operations.
	EnsureComputeEncoderForBlit();
}

void FMetal4CommandEncoder::EnsureComputeEncoderForBlit()
{
	if (!ComputeCommandEncoder)
	{
		BeginComputeCommandEncoding(MTL::DispatchTypeSerial);
	}

	// A blit/AS command follows; it ends the batch window for any barrier cached on a reused encoder.
	InvalidateBatchedBarriers();
}

// Stages valid as afterEncoderStages when a render encoder is active (validator-enforced).
static constexpr MTL::Stages RenderEncoderProducerStages = MTL::StageVertex | MTL::StageObject | MTL::StageMesh;

// Stages valid as a CONSUMER (beforeStages / beforeEncoderStages) when a render encoder is active.
static constexpr MTL::Stages RenderEncoderConsumerStages = MTL::StageVertex | MTL::StageFragment | MTL::StageTile | MTL::StageObject | MTL::StageMesh;

// Legacy alias preserved for non-barrier code paths (fence stage masks). Equivalent to the
// consumer set — every stage the render encoder runs on, regardless of role.
static constexpr MTL::Stages RenderEncoderValidStages = RenderEncoderConsumerStages;

// Valid consumer stages for the unified compute encoder.
static constexpr MTL::Stages ComputeEncoderValidStages = MTL::StageDispatch | MTL::StageBlit | MTL::StageAccelerationStructure;

// Filter a stage mask down to the stages the unified compute encoder can consume.
static MTL::Stages FilterStagesForComputeEncoder(MTL::Stages Stages)
{
	return Stages & ComputeEncoderValidStages;
}

void FMetal4CommandEncoder::BarrierAfterEncoderStages(MTL::Stages AfterEncoderStages, MTL::Stages BeforeEncoderStages, MTL4::VisibilityOptions Visibility)
{
	// Preserved unfiltered for the wrong-encoder-kind stash path below — the next encoder
	// will filter again per its own valid-stage set.
	const MTL::Stages OriginalAfterEncoderStages = AfterEncoderStages;
	const MTL::Stages OriginalBeforeEncoderStages = BeforeEncoderStages;

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	if (IsIntraEncoderAxisSaturated())
	{
		AfterEncoderStages  = GetActiveEncoderProducerStages();
		BeforeEncoderStages = GetActiveEncoderConsumerStages();
	}
#endif

	auto EmitOrStash = [this, OriginalAfterEncoderStages, OriginalBeforeEncoderStages, Visibility](MTL::Stages FilteredAfter, MTL::Stages FilteredBefore, bool bIsRender) {
		const bool bWillEmit  = (FilteredAfter != 0 && FilteredBefore != 0);
		// If filtering zeroed either side, the intra-encoder barrier can't be expressed on this
		// encoder kind — the dependency is necessarily cross-encoder. Defer onto the consumer-side
		// path so the next encoder picks it up. 
		
		const bool bWillStash = !bWillEmit && (OriginalAfterEncoderStages != 0 && OriginalBeforeEncoderStages != 0);
		if (bWillEmit)
		{
			if (bIsRender)
			{
				if (ShouldEmitBatchedBarrier(EMetal4BatchedBarrierType::AfterEncoder, FilteredAfter, FilteredBefore, Visibility))
				{
					METAL_TRACE_BARRIER_ENCODER_STAGES(CommandBuffer, FilteredAfter, FilteredBefore, Visibility);
					RenderCommandEncoder->barrierAfterEncoderStages(FilteredAfter, FilteredBefore, Visibility);
				}
			}
			else
			{
				EmitBatchedComputeBarrier(EMetal4BatchedBarrierType::AfterEncoder, FilteredAfter, FilteredBefore, Visibility);
			}
		}
		else if (bWillStash)
		{
			// Producer / consumer stage roles carry over directly into the cross-encoder slot
			PendingConsumerBarrier.AfterStages  |= OriginalAfterEncoderStages;
			PendingConsumerBarrier.BeforeStages |= OriginalBeforeEncoderStages;
			PendingConsumerBarrier.Visibility    = (MTL4::VisibilityOptions)(PendingConsumerBarrier.Visibility | Visibility);
			PendingConsumerBarrier.bPending      = true;
		}
	};

	if (IsRenderCommandEncoderActive())
	{
		EmitOrStash(AfterEncoderStages & RenderEncoderProducerStages,
		            BeforeEncoderStages & RenderEncoderConsumerStages,
		            /*bIsRender=*/true);
	}
	else if (ComputeCommandEncoder)
	{
		EmitOrStash(FilterStagesForComputeEncoder(AfterEncoderStages),
		            FilterStagesForComputeEncoder(BeforeEncoderStages),
		            /*bIsRender=*/false);
	}
}

void FMetal4CommandEncoder::BarrierAfterQueueStages(MTL::Stages AfterQueueStages, MTL::Stages BeforeStages, MTL4::VisibilityOptions Visibility)
{
#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	if (IsCrossEncoderConsumerAxisSaturated())
	{
		// Producer is queue-wide (any stage on any prior encoder), so saturate to the union
		// of all stages we ever encode. Consumer is bound by this encoder.
		AfterQueueStages = RenderEncoderConsumerStages | ComputeEncoderValidStages;
		BeforeStages     = GetActiveEncoderConsumerStages();
	}
#endif

	auto EmitOrStash = [this, AfterQueueStages, BeforeStages, Visibility](MTL::Stages FilteredBefore, bool bIsRender) {
		if (FilteredBefore != 0)
		{
			if (bIsRender)
			{
				if (ShouldEmitBatchedBarrier(EMetal4BatchedBarrierType::AfterQueue, AfterQueueStages, FilteredBefore, Visibility))
				{
					METAL_TRACE_BARRIER_QUEUE_STAGES(CommandBuffer, AfterQueueStages, FilteredBefore, Visibility);
					RenderCommandEncoder->barrierAfterQueueStages(AfterQueueStages, FilteredBefore, Visibility);
				}
			}
			else
			{
				EmitBatchedComputeBarrier(EMetal4BatchedBarrierType::AfterQueue, AfterQueueStages, FilteredBefore, Visibility);
			}
		}

		// Defer consumer stages that don't fit this encoder kind to the next encoder
		const MTL::Stages DeferredBefore = BeforeStages & ~FilteredBefore;
		if (DeferredBefore != 0)
		{
			PendingConsumerBarrier.AfterStages  |= AfterQueueStages;
			PendingConsumerBarrier.BeforeStages |= DeferredBefore;
			PendingConsumerBarrier.Visibility    = (MTL4::VisibilityOptions)(PendingConsumerBarrier.Visibility | Visibility);
			PendingConsumerBarrier.bPending      = true;
		}
	};

	if (IsRenderCommandEncoderActive())
	{
		EmitOrStash(BeforeStages & RenderEncoderValidStages, /*bIsRender=*/true);
	}
	else if (ComputeCommandEncoder)
	{
		EmitOrStash(FilterStagesForComputeEncoder(BeforeStages), /*bIsRender=*/false);
	}
	else
	{
		// No active encoder. EndResourceTransitions runs after EndEncoding() in the producer's epilogue
		PendingConsumerBarrier.AfterStages  |= AfterQueueStages;
		PendingConsumerBarrier.BeforeStages |= BeforeStages;
		PendingConsumerBarrier.Visibility    = (MTL4::VisibilityOptions)(PendingConsumerBarrier.Visibility | Visibility);
		PendingConsumerBarrier.bPending      = true;
	}
}

void FMetal4CommandEncoder::BarrierAfterStages(MTL::Stages AfterStages, MTL::Stages BeforeQueueStages, MTL4::VisibilityOptions Visibility)
{
#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	if (IsCrossEncoderProducerAxisSaturated())
	{
		// Producer is intra-encoder, consumer is queue-wide. Saturate consumer to the union
		// of every stage we ever encode. barrierAfterStages accepts the full render set;
		// GetActiveEncoderProducerStages is the intra-encoder set.
		AfterStages       = ComputeCommandEncoder ? ComputeEncoderValidStages : RenderEncoderConsumerStages | (IsRenderCommandEncoderActive() ? 0 : ComputeEncoderValidStages);
		BeforeQueueStages = RenderEncoderConsumerStages | ComputeEncoderValidStages;
	}
#endif
	if (IsRenderCommandEncoderActive())
	{
		MTL::Stages FilteredAfter = AfterStages & RenderEncoderConsumerStages;
		if (FilteredAfter == 0 && AfterStages != 0)
		{
			FilteredAfter = RenderEncoderConsumerStages;
		}
		if (FilteredAfter != 0 && ShouldEmitBatchedBarrier(EMetal4BatchedBarrierType::AfterStages, FilteredAfter, BeforeQueueStages, Visibility))
		{
			METAL_TRACE_BARRIER_STAGES(CommandBuffer, FilteredAfter, BeforeQueueStages, Visibility);
			RenderCommandEncoder->barrierAfterStages(FilteredAfter, BeforeQueueStages, Visibility);
		}
	}
	else if (ComputeCommandEncoder)
	{
		const MTL::Stages FilteredAfter = FilterStagesForComputeEncoder(AfterStages);
		
		// When the caller's producer stages were render-only and we landed on a
		// compute encoder, FilteredAfter is zero — the producing render encoder has already
		// ended. Stash the barrier so the next compute encoder emits it.
		const bool bWillStash = (FilteredAfter == 0 && AfterStages != 0);
		if (FilteredAfter != 0)
		{
			EmitBatchedComputeBarrier(EMetal4BatchedBarrierType::AfterStages, FilteredAfter, BeforeQueueStages, Visibility);
		}
		else if (bWillStash)
		{
			PendingConsumerBarrier.AfterStages  |= AfterStages;
			PendingConsumerBarrier.BeforeStages |= BeforeQueueStages;
			PendingConsumerBarrier.Visibility    = (MTL4::VisibilityOptions)(PendingConsumerBarrier.Visibility | Visibility);
			PendingConsumerBarrier.bPending      = true;
		}
	}
	else
	{
		// No active encoder — the producer's encoder has already ended (e.g. a transient-aliasing
		// or ray-tracing EmitProducerBarrier issued after RHIEndRenderPass ran EndEncoding in the
		// producer's epilogue, before the consumer encoder begins). Stash for the consumer.
		PendingConsumerBarrier.AfterStages  |= AfterStages;
		PendingConsumerBarrier.BeforeStages |= BeforeQueueStages;
		PendingConsumerBarrier.Visibility    = (MTL4::VisibilityOptions)(PendingConsumerBarrier.Visibility | Visibility);
		PendingConsumerBarrier.bPending     |= (AfterStages != 0);
	}
}

bool FMetal4CommandEncoder::ShouldEmitBatchedBarrier(EMetal4BatchedBarrierType BarrierType, MTL::Stages AfterStages, MTL::Stages BeforeStages, MTL4::VisibilityOptions Visibility)
{
	// Drop a barrier whose stage and visibility masks are a subset of the last one emitted on this
	// encoder for this type.
	if (!CVarMetal4BatchBarriers.GetValueOnAnyThread())
	{
		return true;
	}

	FMetal4BatchedBarrier& Last = LastBarrier[static_cast<int32>(BarrierType)];
	const bool bSubsumed =
		Last.bValid
		&& (static_cast<uint64>(AfterStages)  & ~static_cast<uint64>(Last.AfterStages))  == 0
		&& (static_cast<uint64>(BeforeStages) & ~static_cast<uint64>(Last.BeforeStages)) == 0
		&& (static_cast<uint64>(Visibility)   & ~static_cast<uint64>(Last.Visibility))   == 0;

	if (bSubsumed)
	{
		return false;
	}

	Last.AfterStages  = AfterStages;
	Last.BeforeStages = BeforeStages;
	Last.Visibility   = Visibility;
	Last.bValid       = true;
	return true;
}

void FMetal4CommandEncoder::EmitBatchedComputeBarrier(EMetal4BatchedBarrierType BarrierType, MTL::Stages AfterStages, MTL::Stages BeforeStages, MTL4::VisibilityOptions Visibility)
{
	if (!ShouldEmitBatchedBarrier(BarrierType, AfterStages, BeforeStages, Visibility))
	{
		return;
	}

	switch (BarrierType)
	{
	case EMetal4BatchedBarrierType::AfterEncoder:
		METAL_TRACE_BARRIER_ENCODER_STAGES(CommandBuffer, AfterStages, BeforeStages, Visibility);
		ComputeCommandEncoder->barrierAfterEncoderStages(AfterStages, BeforeStages, Visibility);
		break;
	case EMetal4BatchedBarrierType::AfterQueue:
		METAL_TRACE_BARRIER_QUEUE_STAGES(CommandBuffer, AfterStages, BeforeStages, Visibility);
		ComputeCommandEncoder->barrierAfterQueueStages(AfterStages, BeforeStages, Visibility);
		break;
	case EMetal4BatchedBarrierType::AfterStages:
		METAL_TRACE_BARRIER_STAGES(CommandBuffer, AfterStages, BeforeStages, Visibility);
		ComputeCommandEncoder->barrierAfterStages(AfterStages, BeforeStages, Visibility);
		break;
	default:
		break;
	}
}

void FMetal4CommandEncoder::FlushBarriers(bool bResetAfterFlush)
{
	MTL_SCOPED_AUTORELEASE_POOL;

	if (IntraPassBarrier.bIsSet)
	{
		BarrierAfterEncoderStages(IntraPassBarrier.BeforeStages, IntraPassBarrier.AfterStages, IntraPassBarrier.Visibility);
		if (bResetAfterFlush)
		{
			IntraPassBarrier.bIsSet = false;
		}
	}
}

void FMetal4CommandEncoder::CloseParkedRenderEncoder()
{
	if (bRenderEncoderParked)
	{
		WriteEncoderEndAnchor();
		RenderCommandEncoder->endEncoding();
		RenderCommandEncoder = nullptr;
		bRenderEncoderParked = false;
	}
}

void FMetal4CommandEncoder::EmitConsumerBarrierForOpenEncoder(MTL::Stages AfterQueueStages, MTL::Stages BeforeStages)
{
#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	if (IsCrossEncoderConsumerAxisSaturated())
	{
		BeforeStages = GetActiveEncoderConsumerStages();
	}
#endif
	const MTL4::VisibilityOptions Visibility = MTL4::VisibilityOptionDevice;
	if (IsRenderCommandEncoderActive())
	{
		const MTL::Stages FilteredBefore = BeforeStages & RenderEncoderValidStages;
		if (FilteredBefore != 0 && ShouldEmitBatchedBarrier(EMetal4BatchedBarrierType::AfterQueue, AfterQueueStages, FilteredBefore, Visibility))
		{
			METAL_TRACE_BARRIER_QUEUE_STAGES(CommandBuffer, AfterQueueStages, FilteredBefore, Visibility);
			RenderCommandEncoder->barrierAfterQueueStages(AfterQueueStages, FilteredBefore, Visibility);
		}
	}
	else if (ComputeCommandEncoder)
	{
		const MTL::Stages FilteredBefore = FilterStagesForComputeEncoder(BeforeStages);
		if (FilteredBefore != 0)
		{
			EmitBatchedComputeBarrier(EMetal4BatchedBarrierType::AfterQueue, AfterQueueStages, FilteredBefore, Visibility);
		}
	}
}

void FMetal4CommandEncoder::EmitQueueWideProducerBarrier(MTL::Stages BeforeQueueStages)
{
#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	if (IsCrossEncoderProducerAxisSaturated())
	{
		BeforeQueueStages = RenderEncoderConsumerStages | ComputeEncoderValidStages;
	}
#endif
	// The after-stages stay StageAll on either encoder kind: they must cover prior encoders' work of any kind.
	const MTL4::VisibilityOptions Visibility = MTL4::VisibilityOptionDevice;
	if (RenderCommandEncoder)
	{
		if (ShouldEmitBatchedBarrier(EMetal4BatchedBarrierType::AfterStages, MTL::StageAll, BeforeQueueStages, Visibility))
		{
			METAL_TRACE_BARRIER_STAGES(CommandBuffer, MTL::StageAll, BeforeQueueStages, Visibility);
			RenderCommandEncoder->barrierAfterStages(MTL::StageAll, BeforeQueueStages, Visibility);
		}
	}
	else if (ComputeCommandEncoder)
	{
		EmitBatchedComputeBarrier(EMetal4BatchedBarrierType::AfterStages, MTL::StageAll, BeforeQueueStages, Visibility);
	}
}

void FMetal4CommandEncoder::EmitBeginTransitionProducerBarrier(MTL::Stages AfterStages, MTL::Stages BeforeQueueStages, bool bResourceAlias)
{
	MTL4::VisibilityOptions Visibility = MTL4::VisibilityOptionDevice;
	if (bResourceAlias)
	{
		Visibility |= MTL4::VisibilityOptionResourceAlias;
	}

	// Needs an open encoder to host it; with none open, the End's barriers carry the ordering.
	if (ComputeCommandEncoder)
	{
		const MTL::Stages ComputeAfter = FilterStagesForComputeEncoder(AfterStages);
		if (ComputeAfter != 0)
		{
			BarrierAfterStages(ComputeAfter, BeforeQueueStages, Visibility);
		}
	}
	else if (IsRenderCommandEncoderActive())
	{
		if ((AfterStages & RenderEncoderConsumerStages) != 0)
		{
			BarrierAfterStages(AfterStages & RenderEncoderConsumerStages, BeforeQueueStages, Visibility);
		}
	}
	else if (bRenderEncoderParked)
	{
		MTL::Stages RenderAfter = AfterStages & RenderEncoderConsumerStages;
#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
		if (IsCrossEncoderProducerAxisSaturated())
		{
			RenderAfter       = RenderEncoderConsumerStages;
			BeforeQueueStages = RenderEncoderConsumerStages | ComputeEncoderValidStages;
		}
#endif
		if (RenderAfter != 0)
		{
			METAL_TRACE_BARRIER_STAGES(CommandBuffer, RenderAfter, BeforeQueueStages, Visibility);
			RenderCommandEncoder->barrierAfterStages(RenderAfter, BeforeQueueStages, Visibility);
		}
	}
}

void FMetal4CommandEncoder::FlushPendingConsumerBarrier()
{
	if (!PendingConsumerBarrier.bPending)
	{
		return;
	}

	// Replay as a queue-stage consumer barrier on the now-active encoder.
	FMetal4PendingConsumerBarrier Replay = PendingConsumerBarrier;
	PendingConsumerBarrier = FMetal4PendingConsumerBarrier{};
	BarrierAfterQueueStages(Replay.AfterStages, Replay.BeforeStages, Replay.Visibility);
}

void FMetal4CommandEncoder::EmitImplicitSharedAttachmentBarrier()
{
	check(IsRenderCommandEncoderActive());
	check(RenderPassDesc4);

	bool bNeedsBarrier = false;

	// Color attachments: barrier if any of the bound color targets uses LoadActionLoad.
	MTL::RenderPassColorAttachmentDescriptorArray* ColorAttachments = RenderPassDesc4->colorAttachments();
	for (uint32 i = 0; i < MaxSimultaneousRenderTargets && !bNeedsBarrier; ++i)
	{
		MTL::RenderPassColorAttachmentDescriptor* ColorAttachment = ColorAttachments->object(i);
		if (ColorAttachment->texture() && ColorAttachment->loadAction() == MTL::LoadActionLoad)
		{
			bNeedsBarrier = true;
		}
	}

	// Depth attachment: barrier on LoadActionLoad.
	if (!bNeedsBarrier && RenderPassDesc4->depthAttachment()->texture() &&
		RenderPassDesc4->depthAttachment()->loadAction() == MTL::LoadActionLoad)
	{
		bNeedsBarrier = true;
	}

	if (!bNeedsBarrier && RenderPassDesc4->stencilAttachment()->texture() &&
		RenderPassDesc4->stencilAttachment()->loadAction() == MTL::LoadActionLoad)
	{
		bNeedsBarrier = true;
	}

	if (!bNeedsBarrier)
	{
		return;
	}

	const MTL4::VisibilityOptions Visibility = (MTL4::VisibilityOptions)(MTL4::VisibilityOptionDevice);
	BarrierAfterQueueStages(MTL::StageFragment, MTL::StageFragment, Visibility);
}

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
FMetal4CommandEncoder::EForceFullBarriersMode FMetal4CommandEncoder::GetForceFullBarriersMode() const
{
	const int32 Value = CVarMetal4ForceFullBarriers.GetValueOnAnyThread();
	if (Value < int32(EForceFullBarriersMode::Off) || Value > int32(EForceFullBarriersMode::SaturateConsumerAndProducer))
	{
		return EForceFullBarriersMode::Off;
	}
	return static_cast<EForceFullBarriersMode>(Value);
}

bool FMetal4CommandEncoder::IsIntraEncoderAxisSaturated() const
{
	const EForceFullBarriersMode Mode = GetForceFullBarriersMode();
	return Mode == EForceFullBarriersMode::SaturateEncoderOnly
	    || Mode == EForceFullBarriersMode::SaturateAllAxes
	    || Mode == EForceFullBarriersMode::SaturateAllPlusPreDraw
	    || Mode == EForceFullBarriersMode::SaturateAllPlusEncoderBegin
	    || Mode == EForceFullBarriersMode::SaturateIntraAndConsumer
	    || Mode == EForceFullBarriersMode::SaturateIntraAndProducer;
}

bool FMetal4CommandEncoder::IsCrossEncoderConsumerAxisSaturated() const
{
	const EForceFullBarriersMode Mode = GetForceFullBarriersMode();
	return Mode == EForceFullBarriersMode::SaturateQueueOnly
	    || Mode == EForceFullBarriersMode::SaturateAllAxes
	    || Mode == EForceFullBarriersMode::SaturateAllPlusPreDraw
	    || Mode == EForceFullBarriersMode::SaturateAllPlusEncoderBegin
	    || Mode == EForceFullBarriersMode::SaturateIntraAndConsumer
	    || Mode == EForceFullBarriersMode::SaturateConsumerAndProducer;
}

bool FMetal4CommandEncoder::IsCrossEncoderProducerAxisSaturated() const
{
	const EForceFullBarriersMode Mode = GetForceFullBarriersMode();
	return Mode == EForceFullBarriersMode::SaturateStagesOnly
	    || Mode == EForceFullBarriersMode::SaturateAllAxes
	    || Mode == EForceFullBarriersMode::SaturateAllPlusPreDraw
	    || Mode == EForceFullBarriersMode::SaturateAllPlusEncoderBegin
	    || Mode == EForceFullBarriersMode::SaturateIntraAndProducer
	    || Mode == EForceFullBarriersMode::SaturateConsumerAndProducer;
}

MTL::Stages FMetal4CommandEncoder::GetActiveEncoderProducerStages() const
{
	if (IsRenderCommandEncoderActive())
	{
		return RenderEncoderProducerStages;
	}
	if (ComputeCommandEncoder)
	{
		return ComputeEncoderValidStages;
	}
	return RenderEncoderProducerStages | ComputeEncoderValidStages;
}

MTL::Stages FMetal4CommandEncoder::GetActiveEncoderConsumerStages() const
{
	if (IsRenderCommandEncoderActive())
	{
		return RenderEncoderConsumerStages;
	}
	if (ComputeCommandEncoder)
	{
		return ComputeEncoderValidStages;
	}
	return RenderEncoderConsumerStages | ComputeEncoderValidStages;
}

void FMetal4CommandEncoder::DebugSaturateBarriersBeforeDraw()
{
	// Debug: full intra-encoder barrier before every draw
	const EForceFullBarriersMode Mode = GetForceFullBarriersMode();
	const bool bPreDrawActive = (Mode == EForceFullBarriersMode::SaturateAllPlusPreDraw)
	                         || (Mode == EForceFullBarriersMode::SaturateAllPlusEncoderBegin);
	if (bPreDrawActive && IsRenderCommandEncoderActive())
	{
		RenderCommandEncoder->barrierAfterEncoderStages(
			RenderEncoderProducerStages,
			RenderEncoderConsumerStages,
			MTL4::VisibilityOptionDevice | MTL4::VisibilityOptionResourceAlias);
	}
}

void FMetal4CommandEncoder::DebugSaturateBarriersAtEncoderBegin()
{
	// Debug: full queue-stage barrier at every encoder begin
	if (GetForceFullBarriersMode() == EForceFullBarriersMode::SaturateAllPlusEncoderBegin)
	{
		const MTL::Stages AllProducerStages = RenderEncoderConsumerStages | ComputeEncoderValidStages;
		if (IsRenderCommandEncoderActive())
		{
			RenderCommandEncoder->barrierAfterQueueStages(
				AllProducerStages,
				RenderEncoderConsumerStages,
				MTL4::VisibilityOptionDevice | MTL4::VisibilityOptionResourceAlias);
		}
		else if (ComputeCommandEncoder)
		{
			ComputeCommandEncoder->barrierAfterQueueStages(
				AllProducerStages,
				ComputeEncoderValidStages,
				MTL4::VisibilityOptionDevice | MTL4::VisibilityOptionResourceAlias);
		}
	}
}
#endif

void FMetal4CommandEncoder::EndEncoding(bool bParkRenderEncoder)
{
	// Cache is scoped to the encoder being ended.
	InvalidateBatchedBarriers();

	// Intra barriers are per-encoder; anything still accumulated can't order work in a later
	// encoder (cross-encoder ordering comes from the producer/consumer axes).
	IntraPassBarrier.bIsSet = false;

	if (IsRenderCommandEncoderActive())
	{
		for (int32 i = 0; i < DebugGroups.Num(); i++)
		{
			RenderCommandEncoder->popDebugGroup();
		}

		if (RenderPassDesc4 && CurrentChainPosition == EMetal4RenderEncoderChainPosition::Standalone)
		{
			MTL::RenderPassColorAttachmentDescriptorArray* ColorAttachments = RenderPassDesc4->colorAttachments();
			for (uint32 i = 0; i < MaxSimultaneousRenderTargets; ++i)
			{
				MTL::RenderPassColorAttachmentDescriptor* ColorAttachment = ColorAttachments->object(i);
				if (ColorAttachment->texture() && ColorAttachment->storeAction() == MTL::StoreActionUnknown)
				{
					const MTL::StoreAction Action = ColorStoreActions[i];
					check(Action != MTL::StoreActionUnknown);
					RenderCommandEncoder->setColorStoreAction(Action, i);
				}
			}

			if (RenderPassDesc4->depthAttachment()->texture() &&
				RenderPassDesc4->depthAttachment()->storeAction() == MTL::StoreActionUnknown)
			{
				const MTL::StoreAction Action = DepthStoreAction;
				check(Action != MTL::StoreActionUnknown);
				RenderCommandEncoder->setDepthStoreAction(Action);
			}

			if (RenderPassDesc4->stencilAttachment()->texture() &&
				RenderPassDesc4->stencilAttachment()->storeAction() == MTL::StoreActionUnknown)
			{
				const MTL::StoreAction Action = StencilStoreAction;
				check(Action != MTL::StoreActionUnknown);
				RenderCommandEncoder->setStencilStoreAction(Action);
			}
		}

		if (bParkRenderEncoder && CurrentChainPosition == EMetal4RenderEncoderChainPosition::Standalone)
		{
			bRenderEncoderParked = true;
		}
		else
		{
			WriteEncoderEndAnchor();
			RenderCommandEncoder->endEncoding();
			RenderCommandEncoder = nullptr;
		}

		// Reset chain-position state so the next render encoder begin doesn't inherit the prior chain's classification.
		CurrentChainPosition = EMetal4RenderEncoderChainPosition::Standalone;
		OwnedRenderPassDesc.reset();
	}

	if (ComputeCommandEncoder)
	{
		for (int32 i = 0; i < DebugGroups.Num(); i++)
		{
			ComputeCommandEncoder->popDebugGroup();
		}

		WriteEncoderEndAnchor();
		ComputeCommandEncoder->endEncoding();
		ComputeCommandEncoder = nullptr;
	}

	ClearShaderBuffersAfterEncoding();

	METAL_TRACE_END_ENCODER(CommandBuffer);
}

void FMetal4CommandEncoder::InsertDebugSignpost(NS::String* String)
{
	METAL_TRACE_DEBUG_GROUP(CommandBuffer, InsertDebugSignpost, String ? String->utf8String() : "");
	if (IsRenderCommandEncoderActive())
	{
		RenderCommandEncoder->insertDebugSignpost(String);
	}
	else if (ComputeCommandEncoder)
	{
		ComputeCommandEncoder->insertDebugSignpost(String);
	}
}

void FMetal4CommandEncoder::PushDebugGroup(NS::String* String)
{
	METAL_TRACE_DEBUG_GROUP(CommandBuffer, PushDebugGroup, String ? String->utf8String() : "");
	FMetalEncoderCommon::PushDebugGroup(String);

	if (IsRenderCommandEncoderActive())
	{
		RenderCommandEncoder->pushDebugGroup(String);
	}
	else if (ComputeCommandEncoder)
	{
		ComputeCommandEncoder->pushDebugGroup(String);
	}
}

void FMetal4CommandEncoder::PopDebugGroup(void)
{
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, PopDebugGroup);
	if (IsRenderCommandEncoderActive())
	{
		RenderCommandEncoder->popDebugGroup();
	}
	else if (ComputeCommandEncoder)
	{
		ComputeCommandEncoder->popDebugGroup();
	}

	FMetalEncoderCommon::PopDebugGroup();
}

void FMetal4CommandEncoder::SetRenderPassDescriptor(MTL::RenderPassDescriptor* RenderPass)
{
	checkf(false, TEXT("FMetal4CommandEncoder::SetRenderPassDescriptor called with MTL::RenderPassDescriptor - use MTL4::RenderPassDescriptor overload"));
}

void FMetal4CommandEncoder::SetRenderPassDescriptor(MTL4::RenderPassDescriptor* RenderPass)
{
	check(RenderPass);

	if(RenderPass != RenderPassDesc4)
	{
		RenderPassDesc4 = RenderPass;
		ResetStoreActions();
	}
	check(RenderPassDesc4);

	ResetShaderBuffers();
}

void FMetal4CommandEncoder::SetViewport(MTL::Viewport const Viewport[], uint32 NumActive)
{
	check(IsRenderCommandEncoderActive());
	METAL_TRACE_VIEWPORT(CommandBuffer, Viewport[0].originX, Viewport[0].originY, Viewport[0].width, Viewport[0].height, NumActive);

	if (NumActive == 1)
	{
		RenderCommandEncoder->setViewport(Viewport[0]);
	}
	else
	{
		RenderCommandEncoder->setViewports(Viewport, NumActive);
	}
}

void FMetal4CommandEncoder::SetScissorRect(MTL::ScissorRect const Rect[], uint32 NumActive)
{
	check(IsRenderCommandEncoderActive());
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetScissorRect);

	if (NumActive == 1)
	{
		RenderCommandEncoder->setScissorRect(Rect[0]);
	}
	else
	{
		RenderCommandEncoder->setScissorRects(Rect, NumActive);
	}
}

void FMetal4CommandEncoder::SetDepthStencilState(MTL::DepthStencilState* DepthStencilState)
{
	check(IsRenderCommandEncoderActive());
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetDepthStencilState);

	RenderCommandEncoder->setDepthStencilState(DepthStencilState ? DepthStencilState : Device.GetDefaultDepthStencilState());
}

#if METAL_RHI_RAYTRACING
void FMetal4CommandEncoder::SetShaderAccelerationStructure(MTL::FunctionType const FunctionType, MTLAccelerationStructurePtr AccelerationStructure, NS::UInteger const Index)
{
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetShaderAccelerationStructure);
	check(0);
}
#endif // METAL_RHI_RAYTRACING

void FMetal4CommandEncoder::SetShaderBuffer(MTL::FunctionType const FunctionType, const FMetalBufferPtr& Buffer, NS::UInteger const Offset, NS::UInteger const Length, NS::UInteger const Index, MTL::ResourceUsage const Usage, EPixelFormat const Format, NS::UInteger const ElementRowPitch, const TArray<TTuple<MTL::Resource*, MTL::ResourceUsage>>& ReferencedResources)
{
	check(Index < ML_MaxBuffers);
	check(Buffer);

	METAL_TRACE_BUFFER(CommandBuffer,
					   SetShaderBuffer,
					   (uint8)FunctionType,
					   (uint8)Index,
					   (uint32)Offset,
					   (uint32)Buffer->GetLength(),
					   (uint64)(uintptr_t)Buffer->GetMTLBuffer());

	FMetalBufferBindings& Bindings      = ShaderBuffers[uint32(FunctionType)];
	Bindings.Buffers[Index]             = nullptr;
	Bindings.Bytes[Index]               = nullptr;
	Bindings.Offsets[Index]             = Offset;
	Bindings.Usage[Index]               = Usage;
	Bindings.Bound                     |= (1u << Index);
	Bindings.SetBufferMetaData(Index, Length, GMetalBufferFormats[Format].DataFormat, ElementRowPitch);

	SetShaderBufferInternal(FunctionType, Buffer, Offset, Index);
}

void FMetal4CommandEncoder::SetShaderData(MTL::FunctionType const FunctionType, FMetalBufferData* Data, NS::UInteger const Offset, NS::UInteger const Index, EPixelFormat const Format, NS::UInteger const ElementRowPitch)
{
	check(Index < ML_MaxBuffers);
	check(Data);

	FMetalBufferPtr Buffer = Device.GetUniformAllocator()->Allocate(Data->Len);
	FMemory::Memcpy(Buffer->Contents(), Data->Data, Data->Len);

	METAL_TRACE_BUFFER(CommandBuffer,
					   SetShaderBuffer,
					   (uint8)FunctionType,
					   (uint8)Index,
					   (uint32)Offset,
					   (uint32)Data->Len,
					   (uint64)(uintptr_t)Buffer->GetMTLBuffer());

	FMetalBufferBindings& Bindings = ShaderBuffers[uint32(FunctionType)];
	Bindings.Buffers[Index]        = Buffer;
	Bindings.Bytes[Index]          = Data;
	Bindings.Offsets[Index]        = Offset;
	Bindings.Usage[Index]          = MTL::ResourceUsageRead;
	Bindings.Bound                |= (1u << Index);
	Bindings.SetBufferMetaData(Index, Data->Len - Offset, GMetalBufferFormats[Format].DataFormat, ElementRowPitch);

	SetShaderBufferInternal(FunctionType, Buffer, Offset, Index);
}

void FMetal4CommandEncoder::SetShaderBytes(MTL::FunctionType const FunctionType, uint8 const* Bytes, NS::UInteger const Length, NS::UInteger const Index)
{
	check(Index < ML_MaxBuffers);

	const FMetalTransientAllocation Allocation = Device.GetUniformAllocator()->AllocateTransient(Length);
	FMemory::Memcpy(Allocation.Contents, Bytes, Length);

	METAL_TRACE_BUFFER(CommandBuffer,
					   SetShaderBuffer,
					   (uint8)FunctionType,
					   (uint8)Index,
					   (uint32)Allocation.Offset,
					   (uint32)Length,
					   (uint64)(uintptr_t)Allocation.Buffer);

	FMetalBufferBindings& Bindings = ShaderBuffers[uint32(FunctionType)];
	Bindings.Buffers[Index]        = nullptr;
	Bindings.Bytes[Index]          = nullptr;
	Bindings.Offsets[Index]        = 0;
	Bindings.Usage[Index]          = MTL::ResourceUsageRead;
	Bindings.Bound                |= (1u << Index);
	Bindings.SetBufferMetaData(Index, Length, GMetalBufferFormats[PF_Unknown].DataFormat, 0);

	AllocateArgumentTable(FunctionType)->setAddress(Allocation.GPUAddress, Index);
}

void FMetal4CommandEncoder::SetShaderTexture(MTL::FunctionType const FunctionType, MTL::Texture* Texture, NS::UInteger const Index, MTL::ResourceUsage const Usage)
{
	check(Index < ML_MaxTextures);
	check(Texture);

	METAL_TRACE_TEXTURE(CommandBuffer, SetShaderTexture, (uint8)FunctionType, (uint8)Index, (uint8)Usage, (uint64)(uintptr_t)Texture);

	uint8 Swizzle[4] = {0,0,0,0};
	static_assert(sizeof(Swizzle) == sizeof(uint32), "Swizzle must be 4 bytes");
	if (Texture->pixelFormat() == MTL::PixelFormatX32_Stencil8 || Texture->pixelFormat() == MTL::PixelFormatX24_Stencil8)
	{
		Swizzle[0] = Swizzle[1] = Swizzle[2] = Swizzle[3] = 1;
	}
	ShaderBuffers[uint32(FunctionType)].SetTextureSwizzle(Index, Swizzle);

	AllocateArgumentTable(FunctionType)->setTexture(Texture->gpuResourceID(), Index);
}

void FMetal4CommandEncoder::SetShaderSamplerState(MTL::FunctionType const FunctionType, MTL::SamplerState* Sampler, NS::UInteger const Index)
{
	check(Index < ML_MaxSamplers);
	check(Sampler);

	METAL_TRACE_CMD_SIMPLE(CommandBuffer, SetShaderSamplerState);

	AllocateArgumentTable(FunctionType)->setSamplerState(Sampler->gpuResourceID(), Index);
}

void FMetal4CommandEncoder::UseIndirectArgumentResource(MTL::Texture* Texture, MTL::ResourceUsage const Usage)
{
}

void FMetal4CommandEncoder::UseIndirectArgumentResource(FMetalBufferPtr Buffer, MTL::ResourceUsage const Usage)
{
}

void FMetal4CommandEncoder::CommitArgumentTables()
{
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, CommitArgumentTables);

	// A dispatch/draw follows; it ends the batch window for any barrier cached on this encoder.
	InvalidateBatchedBarriers();

	if (ComputeCommandEncoder)
	{
		// Compute is single-stage. The kernel binding goes through FunctionTypeKernel.
		if (MTL4ArgumentTablePtr& KernelTable = ArgumentTables[uint32(MTL::FunctionTypeKernel)])
		{
			ComputeCommandEncoder->setArgumentTable(KernelTable.get());
		}
	}
	else if (IsRenderCommandEncoderActive())
	{
		if (MTL4ArgumentTablePtr& VertexTable = ArgumentTables[uint32(MTL::FunctionTypeVertex)])
		{
			RenderCommandEncoder->setArgumentTable(VertexTable.get(), MTL::RenderStageVertex);
		}
		if (MTL4ArgumentTablePtr& FragmentTable = ArgumentTables[uint32(MTL::FunctionTypeFragment)])
		{
			RenderCommandEncoder->setArgumentTable(FragmentTable.get(), MTL::RenderStageFragment);
		}
		if (MTL4ArgumentTablePtr& ObjectTable = ArgumentTables[uint32(MTL::FunctionTypeObject)])
		{
			RenderCommandEncoder->setArgumentTable(ObjectTable.get(), MTL::RenderStageObject);
		}
		if (MTL4ArgumentTablePtr& MeshTable = ArgumentTables[uint32(MTL::FunctionTypeMesh)])
		{
			RenderCommandEncoder->setArgumentTable(MeshTable.get(), MTL::RenderStageMesh);
		}
	}
}

void FMetal4CommandEncoder::SetIntraPassBarrier(MTL::Stages BeforeStage, MTL::Stages AfterStage, bool bResourceAlias)
{
#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	// SetIntraPassBarrier feeds BarrierAfterEncoderStages via FlushBarriers, so it shares the
	// intra-encoder axis. BeforeStage is the producer, AfterStage is the consumer.
	if (IsIntraEncoderAxisSaturated())
	{
		BeforeStage = GetActiveEncoderProducerStages();
		AfterStage  = GetActiveEncoderConsumerStages();
	}
#endif
	MTL4::VisibilityOptions Visibility = MTL4::VisibilityOptionDevice;
	if (bResourceAlias)
	{
		Visibility |= MTL4::VisibilityOptionResourceAlias;
	}

	if (IntraPassBarrier.bIsSet)
	{
		IntraPassBarrier.BeforeStages |= BeforeStage;
		IntraPassBarrier.AfterStages |= AfterStage;
		IntraPassBarrier.Visibility |= Visibility;
	}
	else
	{
		IntraPassBarrier = FMetal4BarrierData(BeforeStage, AfterStage, Visibility);
	}
}

void FMetal4CommandEncoder::EmitProducerBarrier(MTL::Stages BeforeStage, MTL::Stages AfterStage, bool bResourceAlias)
{
	MTL4::VisibilityOptions Visibility = MTL4::VisibilityOptionDevice;
	if (bResourceAlias)
	{
		Visibility |= MTL4::VisibilityOptionResourceAlias;
	}

	BarrierAfterStages(BeforeStage, AfterStage, Visibility);
}

void FMetal4CommandEncoder::EmitConsumerBarrier(MTL::Stages BeforeStage, MTL::Stages AfterStage, bool bResourceAlias)
{
	MTL4::VisibilityOptions Visibility = MTL4::VisibilityOptionDevice;
	if (bResourceAlias)
	{
		Visibility |= MTL4::VisibilityOptionResourceAlias;
	}

	BarrierAfterQueueStages(BeforeStage, AfterStage, Visibility);
}

void FMetal4CommandEncoder::UseResource(MTL::Resource* Resource, MTL::ResourceUsage const Usage)
{
}

void FMetal4CommandEncoder::UseResources(TArray<MTL::Resource*> const& Resources, MTL::ResourceUsage const Usage, MTL::RenderStages RenderStages)
{
}

void FMetal4CommandEncoder::UseHeaps(TArray<MTL::Heap*> const& Heaps, const MTL::FunctionType Function)
{

}

MTL4ArgumentTablePtr& FMetal4CommandEncoder::AllocateArgumentTable(MTL::FunctionType FunctionType)
{
	MTL4ArgumentTablePtr& Table = ArgumentTables[uint32(FunctionType)];
	if (!Table)
	{
		Table = Device.GetArgumentTablePool()->AllocateArgumentTable();
	}
	return Table;
}

void FMetal4CommandEncoder::SetShaderBufferInternal(MTL::FunctionType Function, const FMetalBufferPtr& Buffer, uint32 Offset, uint32 Index)
{
	check(Buffer);
	AllocateArgumentTable(Function)->setAddress(Buffer->GetGPUAddress() + Offset, Index);
}

void FMetal4CommandEncoder::EmitBlitWorkBarriers()
{
	// The blit just recorded is new work: close the barrier batch window so a pre-blit barrier
	// can't subsume an identical-masked one needed after it.
	InvalidateBatchedBarriers();

	// No intra-encoder barrier: same-encoder consumers of a copy are ordered by their RHI transition, as on D3D12.
	BarrierAfterStages(MTL::StageBlit, MTL::StageAll, MTL4::VisibilityOptionDevice);
}

void FMetal4CommandEncoder::FillBuffer(MTL::Buffer* Buffer, NS::Range Range, uint8 Value)
{
	check(Buffer);
	METAL_TRACE_BUFFER(CommandBuffer, FillBuffer, 0, Value, (uint32)Range.location, (uint32)Range.length, (uint64)(uintptr_t)Buffer);
	EnsureComputeEncoderForBlit();

	FlushBarriers();

	ComputeCommandEncoder->fillBuffer(Buffer, Range, Value);

	EmitBlitWorkBarriers();
}

void FMetal4CommandEncoder::CopyFromTextureToBuffer(MTL::Texture* Texture, uint32 SourceSlice, uint32 SourceLevel, MTL::Origin SourceOrigin, MTL::Size SourceSize, FMetalBufferPtr DestBuffer, uint32 DestOffset, uint32 DestBytesPerRow, uint32 DestBytesPerImage, MTL::BlitOption Options)
{
	METAL_TRACE_COPY_TEXTURE_TO_BUFFER(CommandBuffer, (uint64)(uintptr_t)Texture, SourceSlice, SourceLevel, DestBuffer ? (uint64)(uintptr_t)DestBuffer->GetMTLBuffer() : 0, DestOffset, SourceSize.width, SourceSize.height, SourceSize.depth);
	EnsureComputeEncoderForBlit();
	
	FlushBarriers();
	
	if (Texture)
	{
		ComputeCommandEncoder->copyFromTexture(
			Texture,
			SourceSlice,
			SourceLevel,
			SourceOrigin,
			SourceSize,
			DestBuffer->GetMTLBuffer(),
			DestOffset + DestBuffer->GetOffset(),
			DestBytesPerRow,
			DestBytesPerImage,
			Options
		);
	}

	EmitBlitWorkBarriers();
}

void FMetal4CommandEncoder::CopyFromBufferToTexture(FMetalBufferPtr SourceBuffer, uint32 SourceOffset, uint32 SourceBytesPerRow, uint32 SourceBytesPerImage, MTL::Size SourceSize, MTL::Texture* DestTexture, uint32 DestSlice, uint32 DestLevel, MTL::Origin DestOrigin, MTL::BlitOption Options)
{
	METAL_TRACE_COPY_BUFFER_TO_TEXTURE(CommandBuffer, SourceBuffer ? (uint64)(uintptr_t)SourceBuffer->GetMTLBuffer() : 0, SourceOffset, (uint64)(uintptr_t)DestTexture, DestSlice, DestLevel, SourceSize.width, SourceSize.height, SourceSize.depth);
	EnsureComputeEncoderForBlit();

	FlushBarriers();
	
	if (Options == MTL::BlitOptionNone)
	{
		ComputeCommandEncoder->copyFromBuffer(SourceBuffer->GetMTLBuffer(),
											  SourceOffset + SourceBuffer->GetOffset(),
											  SourceBytesPerRow,
											  SourceBytesPerImage,
											  SourceSize,
											  DestTexture,
											  DestSlice,
											  DestLevel,
											  DestOrigin);
	}
	else
	{
		ComputeCommandEncoder->copyFromBuffer(SourceBuffer->GetMTLBuffer(),
											  SourceOffset + SourceBuffer->GetOffset(),
											  SourceBytesPerRow,
											  SourceBytesPerImage,
											  SourceSize,
											  DestTexture,
											  DestSlice,
											  DestLevel,
											  DestOrigin,
											  Options);
	}

	EmitBlitWorkBarriers();
}

void FMetal4CommandEncoder::CopyFromTextureToTexture(MTL::Texture* SourceTexture, uint32 SourceSlice, uint32 SourceLevel, MTL::Origin SourceOrigin, MTL::Size SourceSize, MTL::Texture* DestTexture, uint32 DestSlice, uint32 DestLevel, MTL::Origin DestOrigin)
{
	METAL_TRACE_COPY_TEXTURE_TO_TEXTURE(CommandBuffer, (uint64)(uintptr_t)SourceTexture, SourceSlice, SourceLevel, (uint64)(uintptr_t)DestTexture, DestSlice, DestLevel, SourceSize.width, SourceSize.height, SourceSize.depth);
	EnsureComputeEncoderForBlit();
	
	FlushBarriers();
	
	ComputeCommandEncoder->copyFromTexture(SourceTexture,
										   SourceSlice,
										   SourceLevel,
										   SourceOrigin,
										   SourceSize,
										   DestTexture,
										   DestSlice,
										   DestLevel,
										   DestOrigin);

	EmitBlitWorkBarriers();
}

void FMetal4CommandEncoder::CopyFromTextureToTexture(MTL::Texture* SourceTexture, MTL::Texture* DestTexture)
{
	METAL_TRACE_COPY_TEXTURE_TO_TEXTURE(CommandBuffer, (uint64)(uintptr_t)SourceTexture, 0, 0, (uint64)(uintptr_t)DestTexture, 0, 0, SourceTexture->width(), SourceTexture->height(), SourceTexture->depth());
	EnsureComputeEncoderForBlit();

	FlushBarriers();

	ComputeCommandEncoder->copyFromTexture(SourceTexture, DestTexture);

	EmitBlitWorkBarriers();
}

void FMetal4CommandEncoder::CopyFromBufferToBuffer(FMetalBufferPtr SourceBuffer, NS::UInteger SourceOffset, FMetalBufferPtr DestBuffer, NS::UInteger DestOffset, NS::UInteger Size)
{
	METAL_TRACE_COPY_BUFFER_TO_BUFFER(CommandBuffer, SourceBuffer ? (uint64)(uintptr_t)SourceBuffer->GetMTLBuffer() : 0, SourceOffset, DestBuffer ? (uint64)(uintptr_t)DestBuffer->GetMTLBuffer() : 0, DestOffset, Size);
	EnsureComputeEncoderForBlit();
	
	FlushBarriers();
	
	ComputeCommandEncoder->copyFromBuffer(
		SourceBuffer->GetMTLBuffer(),
		SourceOffset + SourceBuffer->GetOffset(),
		DestBuffer->GetMTLBuffer(),
		DestOffset + DestBuffer->GetOffset(),
		Size
	);

	EmitBlitWorkBarriers();
}

#if METAL_RHI_RAYTRACING

void FMetal4CommandEncoder::BuildAccelerationStructure(MTL::AccelerationStructure* AccelerationStructure, MTL::AccelerationStructureDescriptor* Descriptor, MTL::Buffer* ScratchBuffer, NS::UInteger ScratchBufferOffset)
{
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, BuildAccelerationStructure);
	EnsureComputeEncoderForBlit();

	MTL4::BufferRange Range(ScratchBuffer->gpuAddress() + ScratchBufferOffset, ScratchBuffer->length() - ScratchBufferOffset);
	ComputeCommandEncoder->buildAccelerationStructure(AccelerationStructure, (MTL4::AccelerationStructureDescriptor*)Descriptor, Range);

	InvalidateBatchedBarriers();
}

void FMetal4CommandEncoder::RefitAccelerationStructure(MTL::AccelerationStructure* SourceAccelerationStructure, MTL::AccelerationStructureDescriptor* Descriptor, MTL::AccelerationStructure* DestinationAccelerationStructure, MTL::Buffer* ScratchBuffer, NS::UInteger ScratchBufferOffset)
{
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, RefitAccelerationStructure);
	EnsureComputeEncoderForBlit();

	MTL4::BufferRange Range(ScratchBuffer->gpuAddress() + ScratchBufferOffset, ScratchBuffer->length() - ScratchBufferOffset);
	ComputeCommandEncoder->refitAccelerationStructure(SourceAccelerationStructure, (MTL4::AccelerationStructureDescriptor*)Descriptor, DestinationAccelerationStructure, Range);

	InvalidateBatchedBarriers();
}

void FMetal4CommandEncoder::BuildAccelerationStructureMTL4(MTL::AccelerationStructure* AccelerationStructure, MTL4::AccelerationStructureDescriptor* Descriptor, MTL::Buffer* ScratchBuffer, NS::UInteger ScratchBufferOffset)
{
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, BuildAccelerationStructure);
	EnsureComputeEncoderForBlit();

	MTL4::BufferRange Range(ScratchBuffer->gpuAddress() + ScratchBufferOffset, ScratchBuffer->length() - ScratchBufferOffset);
	ComputeCommandEncoder->buildAccelerationStructure(AccelerationStructure, Descriptor, Range);

	InvalidateBatchedBarriers();
}

void FMetal4CommandEncoder::RefitAccelerationStructureMTL4(MTL::AccelerationStructure* SourceAccelerationStructure, MTL4::AccelerationStructureDescriptor* Descriptor, MTL::AccelerationStructure* DestinationAccelerationStructure, MTL::Buffer* ScratchBuffer, NS::UInteger ScratchBufferOffset)
{
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, RefitAccelerationStructure);
	EnsureComputeEncoderForBlit();

	MTL4::BufferRange Range(ScratchBuffer->gpuAddress() + ScratchBufferOffset, ScratchBuffer->length() - ScratchBufferOffset);
	ComputeCommandEncoder->refitAccelerationStructure(SourceAccelerationStructure, Descriptor, DestinationAccelerationStructure, Range);

	InvalidateBatchedBarriers();
}

void FMetal4CommandEncoder::WriteCompactedAccelerationStructureSize(MTL::AccelerationStructure* AccelerationStructure, MTL::Buffer* Buffer, NS::UInteger Offset)
{
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, WriteCompactedAccelerationStructureSize);
	EnsureComputeEncoderForBlit();

	MTL4::BufferRange Range(Buffer->gpuAddress() + Offset, sizeof(uint64_t));
	ComputeCommandEncoder->writeCompactedAccelerationStructureSize(AccelerationStructure, Range);

	InvalidateBatchedBarriers();
}

void FMetal4CommandEncoder::CopyAndCompactAccelerationStructure(MTL::AccelerationStructure* SourceAccelerationStructure, MTL::AccelerationStructure* DestinationAccelerationStructure)
{
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, CopyAndCompactAccelerationStructure);
	EnsureComputeEncoderForBlit();

	ComputeCommandEncoder->copyAndCompactAccelerationStructure(SourceAccelerationStructure, DestinationAccelerationStructure);

	InvalidateBatchedBarriers();
}

void FMetal4CommandEncoder::CopyAccelerationStructure(MTL::AccelerationStructure* SourceAccelerationStructure, MTL::AccelerationStructure* DestinationAccelerationStructure)
{
	METAL_TRACE_CMD_SIMPLE(CommandBuffer, CopyAccelerationStructure);
	EnsureComputeEncoderForBlit();

	ComputeCommandEncoder->copyAccelerationStructure(SourceAccelerationStructure, DestinationAccelerationStructure);

	InvalidateBatchedBarriers();
}

#endif // METAL_RHI_RAYTRACING

#if METAL_USE_METAL_SHADER_CONVERTER
static uint16_t Metal4IndexToIRIndex(MTL::IndexType IndexType)
{
	return (uint16_t)((uint16_t)IndexType + 1);
}
#endif

void FMetal4CommandEncoder::DrawPrimitives(MTL::PrimitiveType PrimitiveType, uint64 VertexStart, uint64 VertexCount, uint64 InstanceCount, uint64 BaseInstance, bool bBindless)
{
	check(IsRenderCommandEncoderActive());

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	DebugSaturateBarriersBeforeDraw();
#endif

#if METAL_USE_METAL_SHADER_CONVERTER
	if (bBindless)
	{
		IRRuntimeDrawArgument DrawArg = {
			(uint32_t)VertexCount,
			(uint32_t)InstanceCount,
			(uint32_t)VertexStart,
			(uint32_t)BaseInstance
		};
		IRRuntimeDrawParams DrawParams = { .draw = DrawArg };
		uint16_t IRNonIndexedDrawIndex = 0;

		SetShaderBytes(MTL::FunctionType::FunctionTypeVertex, (const uint8*)&DrawParams, sizeof(IRRuntimeDrawParams), kIRArgumentBufferDrawArgumentsBindPoint);
		SetShaderBytes(MTL::FunctionType::FunctionTypeVertex, (const uint8*)&IRNonIndexedDrawIndex, sizeof(uint16_t), kIRArgumentBufferUniformsBindPoint);
	}
#endif

	CommitArgumentTables();
	
	METAL_TRACE_DRAW(GetCommandBuffer(), DrawPrimitives, PrimitiveType, VertexCount, InstanceCount, BaseInstance, 0);
	bRenderEncoderHasDraws = true;
	RenderCommandEncoder->drawPrimitives(PrimitiveType, VertexStart, VertexCount, InstanceCount, BaseInstance);
}

void FMetal4CommandEncoder::DrawPrimitivesIndirect(MTL::PrimitiveType PrimitiveType, FMetalBufferPtr IndirectBuffer, uint64 IndirectBufferOffset, bool bBindless)
{
	check(IsRenderCommandEncoderActive());
	check(IndirectBuffer);

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	DebugSaturateBarriersBeforeDraw();
#endif

#if METAL_USE_METAL_SHADER_CONVERTER
	if (bBindless)
	{
		uint16_t IRNonIndexedDrawIndex = 0;
		SetShaderBuffer(MTL::FunctionType::FunctionTypeVertex, IndirectBuffer, IndirectBufferOffset, IndirectBuffer->GetLength(), kIRArgumentBufferDrawArgumentsBindPoint, MTL::ResourceUsageRead);
		SetShaderBytes(MTL::FunctionType::FunctionTypeVertex, (const uint8*)&IRNonIndexedDrawIndex, sizeof(uint16_t), kIRArgumentBufferUniformsBindPoint);
	}
#endif

	CommitArgumentTables();
	
	// Metal 4 uses GPU address for indirect draws
	METAL_TRACE_CMD_SIMPLE(GetCommandBuffer(), DrawPrimitivesIndirect);
	bRenderEncoderHasDraws = true;
	RenderCommandEncoder->drawPrimitives(PrimitiveType, IndirectBuffer->GetGPUAddress() + IndirectBufferOffset);
}

#if PLATFORM_SUPPORTS_MESH_SHADERS
void FMetal4CommandEncoder::DrawMeshThreadgroups(MTL::Size ThreadgroupsPerGrid, MTL::Size ThreadsPerObjectThreadgroup, MTL::Size ThreadsPerMeshThreadgroup)
{
	check(IsRenderCommandEncoderActive());

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	DebugSaturateBarriersBeforeDraw();
#endif

	CommitArgumentTables();

	METAL_TRACE_CMD_SIMPLE(GetCommandBuffer(), DrawMeshThreadgroups);
	bRenderEncoderHasDraws = true;
	RenderCommandEncoder->drawMeshThreadgroups(ThreadgroupsPerGrid, ThreadsPerObjectThreadgroup, ThreadsPerMeshThreadgroup);
}

void FMetal4CommandEncoder::DrawMeshThreadgroupsIndirect(const FMetalBufferPtr& IndirectBuffer, uint64 IndirectBufferOffset, MTL::Size ThreadsPerObjectThreadgroup, MTL::Size ThreadsPerMeshThreadgroup)
{
	check(IsRenderCommandEncoderActive());
	check(IndirectBuffer);

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	DebugSaturateBarriersBeforeDraw();
#endif

	CommitArgumentTables();

	// Metal 4 takes a GPU address for indirect arguments.
	METAL_TRACE_CMD_SIMPLE(GetCommandBuffer(), DrawMeshThreadgroupsIndirect);
	bRenderEncoderHasDraws = true;
	RenderCommandEncoder->drawMeshThreadgroups(IndirectBuffer->GetGPUAddress() + IndirectBufferOffset, ThreadsPerObjectThreadgroup, ThreadsPerMeshThreadgroup);
}
#endif

void FMetal4CommandEncoder::DrawIndexedPrimitives(MTL::PrimitiveType PrimitiveType, uint64 IndexCount, MTL::IndexType IndexType, FMetalBufferPtr IndexBuffer, uint64 IndexBufferOffset, uint64 InstanceCount, int64 BaseVertex, uint64 BaseInstance, bool bBindless)
{
	check(IsRenderCommandEncoderActive());
	check(IndexBuffer);

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	DebugSaturateBarriersBeforeDraw();
#endif

#if METAL_USE_METAL_SHADER_CONVERTER
	if (bBindless)
	{
		IRRuntimeDrawIndexedArgument DrawIndexedArg = {
			.indexCountPerInstance = (uint32_t)IndexCount,
			.instanceCount = (uint32_t)InstanceCount,
			.startIndexLocation = (uint32_t)IndexBufferOffset,
			.baseVertexLocation = (int32_t)BaseVertex,
			.startInstanceLocation = (uint32_t)BaseInstance
		};
		IRRuntimeDrawParams DrawParams = { .drawIndexed = DrawIndexedArg };
		const uint16_t IRIndexType = Metal4IndexToIRIndex(IndexType);

		SetShaderBytes(MTL::FunctionType::FunctionTypeVertex, (const uint8*)&DrawParams, sizeof(IRRuntimeDrawParams), kIRArgumentBufferDrawArgumentsBindPoint);
		SetShaderBytes(MTL::FunctionType::FunctionTypeVertex, (const uint8*)&IRIndexType, sizeof(uint16_t), kIRArgumentBufferUniformsBindPoint);
	}
#endif

	CommitArgumentTables();
	
	METAL_TRACE_DRAW(GetCommandBuffer(), DrawIndexedPrimitives, PrimitiveType, (uint32)IndexCount, InstanceCount, BaseVertex, BaseInstance);
	bRenderEncoderHasDraws = true;
	
	// Metal 4 uses GPU address for index buffer
	RenderCommandEncoder->drawIndexedPrimitives(PrimitiveType, IndexCount, IndexType,
		IndexBuffer->GetGPUAddress() + IndexBufferOffset,
		IndexBuffer->GetLength() - IndexBufferOffset,
		InstanceCount, BaseVertex, BaseInstance);
}

void FMetal4CommandEncoder::DrawIndexedPrimitivesIndirect(MTL::PrimitiveType PrimitiveType, MTL::IndexType IndexType, FMetalBufferPtr IndexBuffer, FMetalBufferPtr IndirectBuffer, uint64 IndirectBufferOffset, bool bBindless)
{
	check(IsRenderCommandEncoderActive());
	check(IndexBuffer);
	check(IndirectBuffer);

#if !UE_BUILD_SHIPPING && !UE_BUILD_TEST
	DebugSaturateBarriersBeforeDraw();
#endif

#if METAL_USE_METAL_SHADER_CONVERTER
	if (bBindless)
	{
		const uint16_t IRIndexType = Metal4IndexToIRIndex(IndexType);
		SetShaderBuffer(MTL::FunctionType::FunctionTypeVertex, IndirectBuffer, IndirectBufferOffset, IndirectBuffer->GetLength(), kIRArgumentBufferDrawArgumentsBindPoint, MTL::ResourceUsageRead);
		SetShaderBytes(MTL::FunctionType::FunctionTypeVertex, (const uint8*)&IRIndexType, sizeof(uint16_t), kIRArgumentBufferUniformsBindPoint);
	}
#endif

	CommitArgumentTables();
	
	METAL_TRACE_CMD_SIMPLE(GetCommandBuffer(), DrawIndexedPrimitivesIndirect);
	bRenderEncoderHasDraws = true;
	
	// Metal 4 uses GPU addresses for both index and indirect buffers
	RenderCommandEncoder->drawIndexedPrimitives(PrimitiveType, IndexType,
		IndexBuffer->GetGPUAddress(), IndexBuffer->GetLength(),
		IndirectBuffer->GetGPUAddress() + IndirectBufferOffset);
}
