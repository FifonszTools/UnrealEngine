// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WebRHICommandContext.h"
#include "WebRHIShaders.h"
#include "WebRHIQueries.h"
#include "RHICoreShader.h"
#include "RHIUniformBufferUtilities.h"
#include "RHIUtilities.h"

namespace UE::WebRHI
{
	static EWebStage GetStage(EShaderFrequency Frequency)
	{
		return Frequency == SF_Pixel ? EWebStage::Pixel : (Frequency == SF_Compute ? EWebStage::Compute : EWebStage::Vertex);
	}

	static WGPULoadOp ToLoadOp(ERenderTargetLoadAction Action)
	{
		return Action == ERenderTargetLoadAction::ELoad ? WGPULoadOp_Load : WGPULoadOp_Clear;
	}

	static WGPUStoreOp ToStoreOp(ERenderTargetStoreAction Action, const FRHITexture* Texture)
	{
		const bool bKeepsSamples = Action == ERenderTargetStoreAction::EStore || (Action == ERenderTargetStoreAction::EMultisampleResolve && !EnumHasAnyFlags(Texture->GetFlags(), ETextureCreateFlags::Memoryless));
		return bKeepsSamples ? WGPUStoreOp_Store : WGPUStoreOp_Discard;
	}

	static FWebGpuTexture* GetGpu(FRHITexture* Texture)
	{
		FWebRHITexture* WebTexture = FWebRHITexture::Cast(Texture);
		return WebTexture ? WebTexture->Gpu : nullptr;
	}

	static FWebGpuBuffer* GetGpu(FRHIBuffer* Buffer)
	{
		return Buffer ? static_cast<FWebRHIBuffer*>(Buffer)->Gpu : nullptr;
	}

	struct FResourceBinder
	{
		FWebRHICommandContext& Context;
		EWebStage Stage;

		void SetTexture(FRHITexture* Texture, uint16 Index) { Context.BindTexture(Stage, Texture, Index); }
		void SetSRV(FRHIShaderResourceView* SRV, uint16 Index) { Context.BindSRV(Stage, SRV, Index); }
		void SetUAV(FRHIUnorderedAccessView* UAV, uint16 Index, bool bClearResources = false) { Context.BindUAV(Stage, UAV, Index); }
		void SetSampler(FRHISamplerState* Sampler, uint16 Index) { Context.BindSampler(Stage, Sampler, Index); }
		void SetUniformBlock(FRHIShaderResourceView* SRV, uint8 Index) { Context.BindUniformBlock(Stage, SRV, Index); }
#if PLATFORM_SUPPORTS_BINDLESS_RENDERING
		void SetResourceCollection(FRHIResourceCollection* Collection, uint32 Index) { checkf(false, TEXT("WebRHI has no bindless resources")); }
		void SetDescriptorRange(FRHIDescriptorRange* Range, uint32 Index) { checkf(false, TEXT("WebRHI has no bindless resources")); }
#endif
	};
}

using namespace UE::WebRHI;

FWebRHICommandContext::FWebRHICommandContext()
{
	StaticUniformBuffers.SetNumZeroed(MAX_UNIFORM_BUFFER_STATIC_SLOTS);
}

FWebRHICommandContext& FWebRHICommandContext::Get(FRHICommandListBase& RHICmdList)
{
	return static_cast<FWebRHICommandContext&>(RHICmdList.GetContext().GetLowestLevelContext());
}

void FWebRHICommandContext::Finalize(FWebRHIPlatformCommandList& List)
{
	for (FStageState& Stage : Stages)
	{
		Stage.DirtyUniformBuffers = ~0u;
		Stage.bGlobalsDirty = Stage.PackedGlobals.Num() > 0;
		FMemory::Memzero(Stage.UniformBlocks);
	}

	UniformBlockOffsets.Reset();
	List.Stream = MoveTemp(Stream);
	List.Stats = StatEvent;
	StatEvent = {};
}

void FWebRHICommandContext::RecordUploadBuffer(FWebGpuBuffer* Buffer, uint32 Offset, uint32 NumBytes, uint8* Data, bool bDiscard, EWebUploadSource Source)
{
	FWebCmdUploadBuffer& Cmd = Stream.Add<FWebCmdUploadBuffer>();
	Cmd.Buffer = Buffer;
	Cmd.Offset = Offset;
	Cmd.NumBytes = NumBytes;
	Cmd.Data = Data;
	Cmd.bDiscard = bDiscard;
	Cmd.Source = Source;
}

void FWebRHICommandContext::RecordUploadTexture(FWebGpuTexture* Texture, uint32 MipIndex, const FIntVector& Origin, const FIntVector& Extent, uint32 BytesPerRow, uint32 RowsPerImage, uint8* Data)
{
	FWebCmdUploadTexture& Cmd = Stream.Add<FWebCmdUploadTexture>();
	Cmd.Texture = Texture;
	Cmd.MipIndex = MipIndex;
	Cmd.OriginX = Origin.X;
	Cmd.OriginY = Origin.Y;
	Cmd.OriginZ = Origin.Z;
	Cmd.Width = Extent.X;
	Cmd.Height = Extent.Y;
	Cmd.Depth = Extent.Z;
	Cmd.BytesPerRow = BytesPerRow;
	Cmd.RowsPerImage = RowsPerImage;
	Cmd.Data = Data;
}

void FWebRHICommandContext::RecordRetireUniform(const FWebUniformRegion& Region)
{
	Stream.Add<FWebCmdRetireUniform>().Region = Region;
}

void FWebRHICommandContext::RecordPresent(FWebGpuViewport* Viewport, bool bIsLockedToVsync)
{
	FWebCmdPresent& Command = Stream.Add<FWebCmdPresent>();
	Command.Viewport = Viewport;
	Command.bIsLockedToVsync = bIsLockedToVsync;
}

void FWebRHICommandContext::RHIBeginRenderPass(const FRHIRenderPassInfo& InInfo, const TCHAR* InName)
{
	if (InInfo.MultiViewCount > 1)
	{
		UE_LOGF(LogWebRHI, Error, "Render pass '%ls' asks for multi-view rendering, which WebRHI does not report", InName ? InName : TEXT(""));
	}

	FWebCmdBeginRenderPass& Cmd = Stream.Add<FWebCmdBeginRenderPass>();
	for (const FRHIRenderPassInfo::FColorEntry& Entry : InInfo.ColorRenderTargets)
	{
		FRHITexture* Texture = Entry.RenderTarget;
		if (!Texture)
		{
			break;
		}

		const bool bHasResolve = Entry.ResolveTarget && Entry.ResolveTarget != Texture && Texture->GetNumSamples() > 1;
		FWebColorAttachment& Attachment = Cmd.Colors[Cmd.NumColors++];
		Attachment.Texture = GetGpu(Texture);
		Attachment.Resolve = bHasResolve ? GetGpu(Entry.ResolveTarget) : nullptr;
		Attachment.MipIndex = Entry.MipIndex;
		Attachment.Slice = Entry.ArraySlice >= 0 ? uint32(Entry.ArraySlice) : 0;
		Attachment.bHasAllSlices = Entry.ArraySlice < 0;
		Attachment.Load = ToLoadOp(GetLoadAction(Entry.Action));
		Attachment.Store = ToStoreOp(GetStoreAction(Entry.Action), Texture);
		Attachment.bSrgb = EnumHasAnyFlags(Texture->GetFlags(), ETextureCreateFlags::SRGB);
		const FClearValueBinding& Clear = Texture->GetClearBinding();
		if (Clear.ColorBinding == EClearBinding::EColorBound)
		{
			Attachment.ClearColor = Clear.GetClearColor();
		}
		if (Cmd.NumColors == 1)
		{
			Cmd.Width = FMath::Max(Texture->GetSizeX() >> Entry.MipIndex, 1u);
			Cmd.Height = FMath::Max(Texture->GetSizeY() >> Entry.MipIndex, 1u);
		}
	}

	const FRHIRenderPassInfo::FDepthStencilEntry& DepthEntry = InInfo.DepthStencilRenderTarget;
	if (FRHITexture* DepthTexture = DepthEntry.DepthStencilTarget)
	{
		Cmd.Depth = GetGpu(DepthTexture);
		if (Cmd.NumColors == 0)
		{
			Cmd.Width = DepthTexture->GetSizeX();
			Cmd.Height = DepthTexture->GetSizeY();
		}
		const ERenderTargetActions DepthActions = GetDepthActions(DepthEntry.Action);
		const ERenderTargetActions StencilActions = GetStencilActions(DepthEntry.Action);
		Cmd.bDepthReadOnly = !DepthEntry.ExclusiveDepthStencil.IsDepthWrite();
		Cmd.bStencilReadOnly = !DepthEntry.ExclusiveDepthStencil.IsStencilWrite();
		if (!Cmd.bDepthReadOnly)
		{
			Cmd.DepthLoad = ToLoadOp(GetLoadAction(DepthActions));
			Cmd.DepthStore = ToStoreOp(GetStoreAction(DepthActions), DepthTexture);
		}
		if (!Cmd.bStencilReadOnly && Cmd.Depth->bStencil)
		{
			Cmd.StencilLoad = ToLoadOp(GetLoadAction(StencilActions));
			Cmd.StencilStore = ToStoreOp(GetStoreAction(StencilActions), DepthTexture);
		}
		const FClearValueBinding& Clear = DepthTexture->GetClearBinding();
		if (Clear.ColorBinding == EClearBinding::EDepthStencilBound)
		{
			float ClearDepth = 0.0f;
			uint32 ClearStencil = 0;
			Clear.GetDepthStencil(ClearDepth, ClearStencil);
			Cmd.ClearDepth = ClearDepth;
			Cmd.ClearStencil = ClearStencil;
		}
		if (DepthEntry.ResolveTarget)
		{
			UE_LOGF(LogWebRHI, Error, "Render pass '%ls' resolves depth, which WebGPU cannot", InName ? InName : TEXT(""));
		}
	}

	if (Cmd.NumColors == 0 && !Cmd.Depth)
	{
		UE_LOGF(LogWebRHI, Error, "Render pass '%ls' has no attachments, which WebGPU cannot rasterize", InName ? InName : TEXT(""));
	}

	Cmd.NumOcclusionQueries = InInfo.NumOcclusionQueries;
}

void FWebRHICommandContext::RHIEndRenderPass()
{
	Stream.Add<FWebCmdEndRenderPass>();
}

// WebGPU tracks resource usage itself, so transitions record no commands.
void FWebRHICommandContext::RHIBeginTransitions(TArrayView<const FRHITransition*> Transitions)
{
}

void FWebRHICommandContext::RHIEndTransitions(TArrayView<const FRHITransition*> Transitions)
{
}

#if WITH_RHI_BREADCRUMBS
// GPU breadcrumbs are not emitted as WebGPU debug groups yet; they can span submissions, and debug groups cannot.
void FWebRHICommandContext::RHIBeginBreadcrumbGPU(FRHIBreadcrumbNode* Breadcrumb)
{
}

void FWebRHICommandContext::RHIEndBreadcrumbGPU(FRHIBreadcrumbNode* Breadcrumb)
{
}
#endif

void FWebRHICommandContext::BindShader(EWebStage Stage, FRHIShader* Shader, bool bApplyStaticUniformBuffers)
{
	FStageState& State = Stages[uint32(Stage)];
	if (State.Shader != Shader)
	{
		// Slot numbers belong to the shader: another shader may hold a different constant buffer at a uniform block's slot
		FMemory::Memzero(State.UniformBlocks);
	}
	State.Shader = Shader;
	State.DirtyUniformBuffers = ~0u;
	if (bApplyStaticUniformBuffers)
	{
		ApplyStaticUniformBuffers(Stage);
	}
}

void FWebRHICommandContext::ApplyStaticUniformBuffers(EWebStage Stage)
{
	Stages[uint32(Stage)].bStaticUniformBuffersDirty = false;
	if (FRHIShader* Shader = Stages[uint32(Stage)].Shader)
	{
		UE::RHICore::ApplyStaticUniformBuffers(Shader, StaticUniformBuffers,
			[this, Stage](int32 BufferIndex, FRHIUniformBuffer* Buffer)
			{
				SetUniformBuffer(Stage, BufferIndex, Buffer);
			});
	}
}

void FWebRHICommandContext::RHISetComputePipelineState(FRHIComputePipelineState* ComputePipelineState)
{
	FWebRHIComputePipelineState* ComputePipeline = static_cast<FWebRHIComputePipelineState*>(ComputePipelineState);
	Stream.Add<FWebCmdSetComputePipeline>().Pipeline = ComputePipeline->Gpu;
	BindShader(EWebStage::Compute, ComputePipeline->GetComputeShader());
}

void FWebRHICommandContext::RHISetGraphicsPipelineState(FRHIGraphicsPipelineState* GraphicsState, uint32 InStencilRef, bool bApplyAdditionalState)
{
	FWebRHIGraphicsPipelineState* GraphicsPipeline = static_cast<FWebRHIGraphicsPipelineState*>(GraphicsState);
	PrimitiveType = GraphicsPipeline->Initializer.PrimitiveType;
	Stream.Add<FWebCmdSetGraphicsPipeline>().Pipeline = GraphicsPipeline->Gpu;
	Stream.Add<FWebCmdSetStencilRef>().StencilRef = InStencilRef;
	BindShader(EWebStage::Vertex, GraphicsPipeline->GetShader(SF_Vertex), bApplyAdditionalState);
	BindShader(EWebStage::Pixel, GraphicsPipeline->GetShader(SF_Pixel), bApplyAdditionalState);
}

void FWebRHICommandContext::RHISetStencilRef(uint32 InStencilRef)
{
	Stream.Add<FWebCmdSetStencilRef>().StencilRef = InStencilRef;
}

void FWebRHICommandContext::RHISetBlendFactor(const FLinearColor& InBlendFactor)
{
	Stream.Add<FWebCmdSetBlendFactor>().Factor = InBlendFactor;
}

void FWebRHICommandContext::SetUniformBuffer(EWebStage Stage, uint32 Slot, FRHIUniformBuffer* UniformBuffer)
{
	FStageState& State = Stages[uint32(Stage)];
	State.UniformBuffers[Slot] = UniformBuffer;
	State.UniformBlocks[Slot] = nullptr;
	State.DirtyUniformBuffers |= 1u << Slot;
	FWebCmdSetUniformBuffer& Cmd = Stream.Add<FWebCmdSetUniformBuffer>();
	Cmd.Stage = Stage;
	Cmd.Slot = uint16(Slot);
	Cmd.Region = UniformBuffer ? static_cast<FWebRHIUniformBuffer*>(UniformBuffer)->Region : FWebUniformRegion();
}

void FWebRHICommandContext::RecordDeleteBuffer(FWebGpuBuffer* Buffer)
{
	if (Buffer)
	{
		Stream.Add<FWebCmdDeleteBuffer>().Buffer = Buffer;
	}
}

void FWebRHICommandContext::OnUniformBufferUpdated(FRHIUniformBuffer* UniformBuffer)
{
	for (uint32 Stage = 0; Stage < uint32(EWebStage::Num); ++Stage)
	{
		for (uint32 Slot = 0; Slot < UE_ARRAY_COUNT(Stages[Stage].UniformBuffers); ++Slot)
		{
			if (Stages[Stage].UniformBuffers[Slot] == UniformBuffer)
			{
				SetUniformBuffer(EWebStage(Stage), Slot, UniformBuffer);
			}
		}
	}
}

// A buffer view bound as a uniform buffer (a uniform block member: the UBO_<Buffer>_<Member> constant buffer)
void FWebRHICommandContext::BindUniformBlock(EWebStage Stage, FRHIShaderResourceView* SRV, uint8 Index)
{
	Stages[uint32(Stage)].UniformBuffers[Index] = nullptr;
	Stages[uint32(Stage)].UniformBlocks[Index] = SRV;
	EmitUniformBlock(Stage, Index);
}

void FWebRHICommandContext::EmitUniformBlock(EWebStage Stage, uint8 Index)
{
	FRHIShaderResourceView* SRV = Stages[uint32(Stage)].UniformBlocks[Index];
	FWebCmdSetUniformBuffer& Cmd = Stream.Add<FWebCmdSetUniformBuffer>();
	Cmd.Stage = Stage;
	Cmd.Slot = Index;
	Cmd.Region = FWebUniformRegion();
	if (!SRV)
	{
		return;
	}

	const TPair<FRHIShaderResourceView*, uint32>* Offset = UniformBlockOffsets.FindByPredicate([SRV](const TPair<FRHIShaderResourceView*, uint32>& Entry) { return Entry.Key == SRV; });
	const uint32 DynamicOffset = Offset ? Offset->Value : 0u;
	const FWebBindingSource Source = static_cast<FWebRHIShaderResourceView*>(SRV)->GetSource();
	UE::RHI::Private::ValidateUniformBlockBind(*SRV, SRV->GetDesc().Buffer.SRV.OffsetInBytes, DynamicOffset, GetUniformAlignment());
	if (!Source.Buffer)
	{
		return;
	}

	Cmd.Region.Page = Source.Buffer;
	Cmd.Region.Offset = uint32(Source.Buffer->BaseOffset) + Source.Offset + DynamicOffset;
	Cmd.Region.Size = UE::RHI::Private::GetUniformBlockBindSize(*SRV);
}

void FWebRHICommandContext::RHISetUniformBlockOffset(FRHIShaderResourceView* SRV, uint32 Offset)
{
	TPair<FRHIShaderResourceView*, uint32>* Entry = UniformBlockOffsets.FindByPredicate([SRV](const TPair<FRHIShaderResourceView*, uint32>& Pair) { return Pair.Key == SRV; });
	if (!Entry)
	{
		Entry = &UniformBlockOffsets.Emplace_GetRef(SRV, 0u);
	}
	if (Entry->Value == Offset)
	{
		return;
	}
	Entry->Value = Offset;
	for (uint32 Stage = 0; Stage < uint32(EWebStage::Num); ++Stage)
	{
		for (uint8 Index = 0; Index < UE_ARRAY_COUNT(Stages[Stage].UniformBlocks); ++Index)
		{
			if (Stages[Stage].UniformBlocks[Index] == SRV)
			{
				EmitUniformBlock(EWebStage(Stage), Index);
			}
		}
	}
}

void FWebRHICommandContext::BindTexture(EWebStage Stage, FRHITexture* Texture, uint16 Index)
{
	FWebRHITexture* WebTexture = FWebRHITexture::Cast(Texture);
	FWebCmdSetResource& Cmd = Stream.Add<FWebCmdSetResource>();
	Cmd.Stage = Stage;
	Cmd.SlotType = EWebResourceSlot::SRV;
	Cmd.Index = Index;
	Cmd.Source.TextureView = WebTexture ? WebTexture->DefaultView : nullptr;
}

void FWebRHICommandContext::BindSRV(EWebStage Stage, FRHIShaderResourceView* SRV, uint16 Index)
{
	FWebCmdSetResource& Cmd = Stream.Add<FWebCmdSetResource>();
	Cmd.Stage = Stage;
	Cmd.SlotType = EWebResourceSlot::SRV;
	Cmd.Index = Index;
	if (SRV)
	{
		Cmd.Source = static_cast<FWebRHIShaderResourceView*>(SRV)->GetSource();
	}
}

void FWebRHICommandContext::BindUAV(EWebStage Stage, FRHIUnorderedAccessView* UAV, uint16 Index)
{
	FWebCmdSetResource& Cmd = Stream.Add<FWebCmdSetResource>();
	Cmd.Stage = Stage;
	Cmd.SlotType = EWebResourceSlot::UAV;
	Cmd.Index = Index;
	if (UAV)
	{
		Cmd.Source = static_cast<FWebRHIUnorderedAccessView*>(UAV)->GetSource();
	}
}

void FWebRHICommandContext::BindSampler(EWebStage Stage, FRHISamplerState* Sampler, uint16 Index)
{
	FWebCmdSetSampler& Cmd = Stream.Add<FWebCmdSetSampler>();
	Cmd.Stage = Stage;
	Cmd.Index = Index;
	Cmd.Sampler = Sampler ? static_cast<FWebRHISamplerState*>(Sampler)->Gpu : nullptr;
}

void FWebRHICommandContext::SetShaderParameters(EWebStage Stage, FRHIShader* Shader, TConstArrayView<uint8> InParametersData, TConstArrayView<FRHIShaderParameter> InParameters, TConstArrayView<FRHIShaderParameterResource> InResourceParameters)
{
	FStageState& State = Stages[uint32(Stage)];
	for (const FRHIShaderParameter& Parameter : InParameters)
	{
		checkf(Parameter.BufferIndex == 0, TEXT("WebRHI packs loose parameters into the stage's globals only"));
		const int32 End = int32(Parameter.BaseIndex) + Parameter.ByteSize;
		if (State.PackedGlobals.Num() < End)
		{
			State.PackedGlobals.SetNumZeroed(Align(End, 16));
		}
		FMemory::Memcpy(State.PackedGlobals.GetData() + Parameter.BaseIndex, InParametersData.GetData() + Parameter.ByteOffset, Parameter.ByteSize);
		State.bGlobalsDirty = true;
	}

	for (const FRHIShaderParameterResource& Parameter : InResourceParameters)
	{
		switch (Parameter.Type)
		{
		case FRHIShaderParameterResource::EType::Texture:
			BindTexture(Stage, static_cast<FRHITexture*>(Parameter.Resource), Parameter.Index);
			break;
		case FRHIShaderParameterResource::EType::ResourceView:
			BindSRV(Stage, static_cast<FRHIShaderResourceView*>(Parameter.Resource), Parameter.Index);
			break;
		case FRHIShaderParameterResource::EType::UnorderedAccessView:
			BindUAV(Stage, static_cast<FRHIUnorderedAccessView*>(Parameter.Resource), Parameter.Index);
			break;
		case FRHIShaderParameterResource::EType::Sampler:
			BindSampler(Stage, static_cast<FRHISamplerState*>(Parameter.Resource), Parameter.Index);
			break;
		case FRHIShaderParameterResource::EType::UniformBuffer:
			SetUniformBuffer(Stage, Parameter.Index, static_cast<FRHIUniformBuffer*>(Parameter.Resource));
			break;
		default:
			checkf(false, TEXT("WebRHI has no bindless resources"));
			break;
		}
	}
}

void FWebRHICommandContext::RHISetShaderParameters(FRHIComputeShader* ComputeShader, TConstArrayView<uint8> InParametersData, TConstArrayView<FRHIShaderParameter> InParameters, TConstArrayView<FRHIShaderParameterResource> InResourceParameters, TConstArrayView<FRHIShaderParameterResource> InBindlessParameters)
{
	SetShaderParameters(EWebStage::Compute, ComputeShader, InParametersData, InParameters, InResourceParameters);
}

void FWebRHICommandContext::RHISetShaderParameters(FRHIGraphicsShader* Shader, TConstArrayView<uint8> InParametersData, TConstArrayView<FRHIShaderParameter> InParameters, TConstArrayView<FRHIShaderParameterResource> InResourceParameters, TConstArrayView<FRHIShaderParameterResource> InBindlessParameters)
{
	SetShaderParameters(GetStage(Shader->GetFrequency()), Shader, InParametersData, InParameters, InResourceParameters);
}

void FWebRHICommandContext::RHISetStaticUniformBuffers(const FUniformBufferStaticBindings& InUniformBuffers)
{
	FMemory::Memzero(StaticUniformBuffers.GetData(), StaticUniformBuffers.Num() * sizeof(FRHIUniformBuffer*));
	for (int32 Index = 0; Index < InUniformBuffers.GetUniformBufferCount(); ++Index)
	{
		StaticUniformBuffers[InUniformBuffers.GetSlot(Index)] = InUniformBuffers.GetUniformBuffer(Index);
	}
	for (FStageState& State : Stages)
	{
		State.bStaticUniformBuffersDirty = true;
	}
}

void FWebRHICommandContext::RHISetStaticUniformBuffer(FUniformBufferStaticSlot Slot, FRHIUniformBuffer* UniformBuffer)
{
	StaticUniformBuffers[Slot] = UniformBuffer;
	for (FStageState& State : Stages)
	{
		State.bStaticUniformBuffersDirty = true;
	}
}

void FWebRHICommandContext::CommitStage(EWebStage Stage)
{
	FStageState& State = Stages[uint32(Stage)];
	if (!State.Shader)
	{
		return;
	}
	if (State.bStaticUniformBuffersDirty)
	{
		ApplyStaticUniformBuffers(Stage);
	}
	if (State.bGlobalsDirty)
	{
		const uint32 NumBytes = State.PackedGlobals.Num();
		FWebCmdSetPackedGlobals& Cmd = Stream.Add<FWebCmdSetPackedGlobals>(NumBytes);
		Cmd.Stage = Stage;
		Cmd.NumBytes = NumBytes;
		FMemory::Memcpy(FWebCommandStream::GetPayload(Cmd), State.PackedGlobals.GetData(), NumBytes);
		State.bGlobalsDirty = false;
	}
	if (State.DirtyUniformBuffers & State.Shader->GetShaderResourceTable().GetResourceTableBits())
	{
		UE::RHI::Private::SetUniformBufferResourcesFromTables(FResourceBinder{ *this, Stage }, *State.Shader, State.DirtyUniformBuffers, State.UniformBuffers
#if ENABLE_RHI_VALIDATION
			, nullptr
#endif
		);
	}
	State.DirtyUniformBuffers = 0;
}

void FWebRHICommandContext::CommitGraphics()
{
	CommitStage(EWebStage::Vertex);
	CommitStage(EWebStage::Pixel);
}

void FWebRHICommandContext::CommitCompute()
{
	CommitStage(EWebStage::Compute);
}

uint32 FWebRHICommandContext::GetVertexCount(uint32 NumPrimitives) const
{
	return GetVertexCountForPrimitiveCount(NumPrimitives, PrimitiveType);
}

void FWebRHICommandContext::RHIDispatchComputeShader(uint32 ThreadGroupCountX, uint32 ThreadGroupCountY, uint32 ThreadGroupCountZ)
{
	CommitCompute();
	FWebCmdDispatch& Cmd = Stream.Add<FWebCmdDispatch>();
	Cmd.X = ThreadGroupCountX;
	Cmd.Y = ThreadGroupCountY;
	Cmd.Z = ThreadGroupCountZ;
	RHI_DISPATCH_CALL_INC();
}

void FWebRHICommandContext::RHIDispatchIndirectComputeShader(FRHIBuffer* ArgumentBuffer, uint32 ArgumentOffset)
{
	CommitCompute();
	FWebCmdDispatchIndirect& Cmd = Stream.Add<FWebCmdDispatchIndirect>();
	Cmd.ArgumentBuffer = GetGpu(ArgumentBuffer);
	Cmd.ArgumentOffset = ArgumentOffset;
	RHI_DISPATCH_CALL_INC();
}

void FWebRHICommandContext::RHIClearUAVFloat(FRHIUnorderedAccessView* UnorderedAccessViewRHI, const FVector4f& Values)
{
	FWebCmdClearUAV& Cmd = Stream.Add<FWebCmdClearUAV>();
	Cmd.Target = static_cast<FWebRHIUnorderedAccessView*>(UnorderedAccessViewRHI)->GetSource();
	Cmd.FloatValues = Values;
	Cmd.bFloat = true;
}

void FWebRHICommandContext::RHIClearUAVUint(FRHIUnorderedAccessView* UnorderedAccessViewRHI, const FUintVector4& Values)
{
	FWebCmdClearUAV& Cmd = Stream.Add<FWebCmdClearUAV>();
	Cmd.Target = static_cast<FWebRHIUnorderedAccessView*>(UnorderedAccessViewRHI)->GetSource();
	Cmd.UintValues = Values;
	Cmd.bFloat = false;
}

void FWebRHICommandContext::RHICopyBufferRegion(FRHIBuffer* DestBuffer, uint64 DstOffset, FRHIBuffer* SourceBuffer, uint64 SrcOffset, uint64 NumBytes)
{
	FWebCmdCopyBuffer& Cmd = Stream.Add<FWebCmdCopyBuffer>();
	Cmd.Source = GetGpu(SourceBuffer);
	Cmd.SourceOffset = SrcOffset;
	Cmd.Dest = GetGpu(DestBuffer);
	Cmd.DestOffset = DstOffset;
	Cmd.NumBytes = NumBytes;
}

void FWebRHICommandContext::RHICopyToStagingBuffer(FRHIBuffer* SourceBufferRHI, FRHIStagingBuffer* DestinationStagingBufferRHI, uint32 InOffset, uint32 InNumBytes)
{
	FWebRHIStagingBuffer* Staging = static_cast<FWebRHIStagingBuffer*>(DestinationStagingBufferRHI);
	const uint32 Lead = InOffset & 3u;
	if (!Staging->Gpu || Staging->Gpu->Size < Lead + InNumBytes)
	{
		RecordDeleteBuffer(Staging->Gpu);
		Staging->Gpu = CreateGpuBuffer(Lead + InNumBytes, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst, TEXT("WebRHIStagingBuffer"));
		Staging->Gpu->Shadow = MakeShared<FWebStagingShadow>();
		Staging->Gpu->Shadow->Data.SetNumUninitialized(Staging->Gpu->Size);
		Staging->GpuSizeBytes = Staging->Gpu->Size;
	}
	FWebCmdCopyToStaging& Cmd = Stream.Add<FWebCmdCopyToStaging>();
	Cmd.Source = GetGpu(SourceBufferRHI);
	Cmd.Staging = Staging->Gpu;
	Cmd.Offset = InOffset - Lead;
	Cmd.Lead = Lead;
	Cmd.NumBytes = InNumBytes;
	Cmd.Generation = ++Staging->Gpu->Shadow->Recorded;
	Staging->Lead = Lead;
}

void FWebRHICommandContext::RecordWriteFence(FWebGpuFence* Fence, uint64 Generation)
{
	FWebCmdWriteFence& Cmd = Stream.Add<FWebCmdWriteFence>();
	Cmd.Fence = Fence;
	Cmd.Generation = Generation;
}

void FWebRHICommandContext::RHISetMultipleViewports(uint32 Count, const FViewportBounds* Data)
{
	checkf(Count == 1, TEXT("WebRHI reports one viewport (GSupportsMultipleRenderTargets viewports are not available)"));
	RHISetViewport(Data[0].TopLeftX, Data[0].TopLeftY, Data[0].MinDepth, Data[0].TopLeftX + Data[0].Width, Data[0].TopLeftY + Data[0].Height, Data[0].MaxDepth);
}

void FWebRHICommandContext::RecordBeginQuery(FWebGpuQuery* Query, uint64 Generation)
{
	FWebCmdQuery& Cmd = Stream.Add<FWebCmdQuery>();
	Cmd.Query = Query;
	Cmd.Generation = Generation;
}

void FWebRHICommandContext::RHIBeginRenderQuery(FRHIRenderQuery* RenderQuery)
{
	checkNoEntry();
}

void FWebRHICommandContext::RHIEndRenderQuery(FRHIRenderQuery* RenderQuery)
{
	Stream.Add<FWebCmdEndQuery>().Query = static_cast<FWebRHIRenderQuery*>(RenderQuery)->Gpu;
}

void FWebRHICommandContext::RHISetStreamSource(uint32 StreamIndex, FRHIBuffer* VertexBuffer, uint32 Offset)
{
	FWebCmdSetVertexBuffer& Cmd = Stream.Add<FWebCmdSetVertexBuffer>();
	Cmd.Slot = StreamIndex;
	Cmd.Buffer = GetGpu(VertexBuffer);
	Cmd.Offset = Offset;
}

void FWebRHICommandContext::RHISetViewport(float MinX, float MinY, float MinZ, float MaxX, float MaxY, float MaxZ)
{
	FWebCmdSetViewport& Cmd = Stream.Add<FWebCmdSetViewport>();
	Cmd.X = MinX;
	Cmd.Y = MinY;
	Cmd.Width = MaxX - MinX;
	Cmd.Height = MaxY - MinY;
	Cmd.MinZ = MinZ;
	Cmd.MaxZ = MaxZ;
}

void FWebRHICommandContext::RHISetScissorRect(bool bEnable, uint32 MinX, uint32 MinY, uint32 MaxX, uint32 MaxY)
{
	FWebCmdSetScissor& Cmd = Stream.Add<FWebCmdSetScissor>();
	Cmd.bEnable = bEnable;
	Cmd.MinX = MinX;
	Cmd.MinY = MinY;
	Cmd.MaxX = MaxX;
	Cmd.MaxY = MaxY;
}

void FWebRHICommandContext::RHIDrawPrimitive(uint32 BaseVertexIndex, uint32 NumPrimitives, uint32 NumInstances)
{
	CommitGraphics();
	FWebCmdDraw& Cmd = Stream.Add<FWebCmdDraw>();
	Cmd.VertexCount = GetVertexCount(NumPrimitives);
	Cmd.InstanceCount = FMath::Max(NumInstances, 1u);
	Cmd.FirstVertex = BaseVertexIndex;
	Cmd.FirstInstance = 0;
	RHI_DRAW_CALL_STATS(PrimitiveType, Cmd.VertexCount, NumPrimitives, NumInstances);
}

void FWebRHICommandContext::RHIDrawPrimitiveIndirect(FRHIBuffer* ArgumentBuffer, uint32 ArgumentOffset)
{
	CommitGraphics();
	FWebCmdDrawIndirect& Cmd = Stream.Add<FWebCmdDrawIndirect>();
	Cmd.IndexBuffer = nullptr;
	Cmd.IndexFormat = WGPUIndexFormat_Undefined;
	Cmd.ArgumentBuffer = GetGpu(ArgumentBuffer);
	Cmd.ArgumentOffset = ArgumentOffset;
	RHI_DRAW_CALL_INC();
}

void FWebRHICommandContext::RHIDrawIndexedPrimitive(FRHIBuffer* IndexBuffer, int32 BaseVertexIndex, uint32 FirstInstance, uint32 NumVertices, uint32 StartIndex, uint32 NumPrimitives, uint32 NumInstances)
{
	CommitGraphics();
	FWebCmdDrawIndexed& Cmd = Stream.Add<FWebCmdDrawIndexed>();
	Cmd.IndexBuffer = GetGpu(IndexBuffer);
	Cmd.IndexFormat = IndexBuffer->GetStride() == 4 ? WGPUIndexFormat_Uint32 : WGPUIndexFormat_Uint16;
	Cmd.IndexCount = GetVertexCount(NumPrimitives);
	Cmd.InstanceCount = FMath::Max(NumInstances, 1u);
	Cmd.FirstIndex = StartIndex;
	Cmd.BaseVertex = BaseVertexIndex;
	Cmd.FirstInstance = FirstInstance;
	RHI_DRAW_CALL_STATS(PrimitiveType, NumVertices, NumPrimitives, NumInstances);
}

void FWebRHICommandContext::RHIDrawIndexedPrimitiveIndirect(FRHIBuffer* IndexBuffer, FRHIBuffer* ArgumentBuffer, uint32 ArgumentOffset)
{
	CommitGraphics();
	FWebCmdDrawIndirect& Cmd = Stream.Add<FWebCmdDrawIndirect>();
	Cmd.IndexBuffer = GetGpu(IndexBuffer);
	Cmd.IndexFormat = IndexBuffer->GetStride() == 4 ? WGPUIndexFormat_Uint32 : WGPUIndexFormat_Uint16;
	Cmd.ArgumentBuffer = GetGpu(ArgumentBuffer);
	Cmd.ArgumentOffset = ArgumentOffset;
	RHI_DRAW_CALL_INC();
}

// GSupportsDepthBoundsTest is false, so the renderer does not ask for depth bounds.
void FWebRHICommandContext::RHISetDepthBounds(float MinDepth, float MaxDepth)
{
}

void FWebRHICommandContext::RHICopyTexture(FRHITexture* SourceTexture, FRHITexture* DestTexture, const FRHICopyTextureInfo& CopyInfo)
{
	FWebCmdCopyTexture& Cmd = Stream.Add<FWebCmdCopyTexture>();
	Cmd.Source = GetGpu(SourceTexture);
	Cmd.Dest = GetGpu(DestTexture);
	Cmd.Info = CopyInfo;
}
