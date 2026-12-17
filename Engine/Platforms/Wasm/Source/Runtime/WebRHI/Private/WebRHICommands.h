// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "WebRHIResources.h"
#include "RHICommandList.h"

struct FWebGpuGraphicsPipeline;
struct FWebGpuComputePipeline;
struct FWebGpuFence;
struct FWebGpuQuery;

enum class EWebStage : uint8
{
	Vertex,
	Pixel,
	Compute,
	Num
};

enum class EWebCommand : uint8
{
	BeginRenderPass,
	EndRenderPass,
	SetGraphicsPipeline,
	SetComputePipeline,
	SetViewport,
	SetScissor,
	SetStencilRef,
	SetBlendFactor,
	SetVertexBuffer,
	SetUniformBuffer,
	SetResource,
	SetSampler,
	SetPackedGlobals,
	Draw,
	DrawIndexed,
	DrawIndirect,
	Dispatch,
	DispatchIndirect,
	CopyBuffer,
	CopyTexture,
	CopyToStaging,
	UploadBuffer,
	UploadTexture,
	ClearUAV,
	WriteFence,
	BeginQuery,
	EndQuery,
	RetireUniform,
	DeleteBuffer,
	Present,
};

struct FWebCommandHeader
{
	EWebCommand Type;
	uint32 Size;
};

template <EWebCommand InType>
struct TWebCommand : FWebCommandHeader
{
	static constexpr EWebCommand StaticType = InType;
};

struct FWebColorAttachment
{
	FWebGpuTexture* Texture = nullptr;
	FWebGpuTexture* Resolve = nullptr;
	uint32 MipIndex = 0;
	uint32 Slice = 0;
	WGPULoadOp Load = WGPULoadOp_Clear;
	WGPUStoreOp Store = WGPUStoreOp_Store;
	bool bSrgb = false;
	bool bHasAllSlices = false;
	FLinearColor ClearColor = FLinearColor::Black;
};

struct FWebCmdBeginRenderPass : TWebCommand<EWebCommand::BeginRenderPass>
{
	FWebColorAttachment Colors[MaxSimultaneousRenderTargets];
	uint32 NumColors = 0;
	FWebGpuTexture* Depth = nullptr;
	uint32 DepthMip = 0;
	uint32 DepthSlice = 0;
	WGPULoadOp DepthLoad = WGPULoadOp_Undefined;
	WGPUStoreOp DepthStore = WGPUStoreOp_Undefined;
	WGPULoadOp StencilLoad = WGPULoadOp_Undefined;
	WGPUStoreOp StencilStore = WGPUStoreOp_Undefined;
	bool bDepthReadOnly = false;
	bool bStencilReadOnly = false;
	float ClearDepth = 0.0f;
	uint32 ClearStencil = 0;
	uint32 NumOcclusionQueries = 0;
	uint32 Width = 0;
	uint32 Height = 0;
};

struct FWebCmdEndRenderPass : TWebCommand<EWebCommand::EndRenderPass> {};

struct FWebCmdSetGraphicsPipeline : TWebCommand<EWebCommand::SetGraphicsPipeline>
{
	FWebGpuGraphicsPipeline* Pipeline = nullptr;
};

struct FWebCmdSetComputePipeline : TWebCommand<EWebCommand::SetComputePipeline>
{
	FWebGpuComputePipeline* Pipeline = nullptr;
};

struct FWebCmdSetViewport : TWebCommand<EWebCommand::SetViewport>
{
	float X, Y, Width, Height, MinZ, MaxZ;
};

struct FWebCmdSetScissor : TWebCommand<EWebCommand::SetScissor>
{
	bool bEnable;
	uint32 MinX, MinY, MaxX, MaxY;
};

struct FWebCmdSetStencilRef : TWebCommand<EWebCommand::SetStencilRef>
{
	uint32 StencilRef;
};

struct FWebCmdSetBlendFactor : TWebCommand<EWebCommand::SetBlendFactor>
{
	FLinearColor Factor;
};

struct FWebCmdSetVertexBuffer : TWebCommand<EWebCommand::SetVertexBuffer>
{
	uint32 Slot;
	FWebGpuBuffer* Buffer;
	uint32 Offset;
};

struct FWebCmdSetUniformBuffer : TWebCommand<EWebCommand::SetUniformBuffer>
{
	EWebStage Stage;
	uint16 Slot;
	FWebUniformRegion Region;
};

enum class EWebResourceSlot : uint8
{
	SRV,
	UAV,
};

struct FWebCmdSetResource : TWebCommand<EWebCommand::SetResource>
{
	EWebStage Stage;
	EWebResourceSlot SlotType;
	uint16 Index;
	FWebBindingSource Source;
};

struct FWebCmdSetSampler : TWebCommand<EWebCommand::SetSampler>
{
	EWebStage Stage;
	uint16 Index;
	FWebGpuSampler* Sampler;
};

// Followed by NumBytes of data
struct FWebCmdSetPackedGlobals : TWebCommand<EWebCommand::SetPackedGlobals>
{
	EWebStage Stage;
	uint32 NumBytes;
};

struct FWebCmdDraw : TWebCommand<EWebCommand::Draw>
{
	uint32 VertexCount, InstanceCount, FirstVertex, FirstInstance;
};

struct FWebCmdDrawIndexed : TWebCommand<EWebCommand::DrawIndexed>
{
	FWebGpuBuffer* IndexBuffer;
	WGPUIndexFormat IndexFormat;
	uint32 IndexCount, InstanceCount, FirstIndex;
	int32 BaseVertex;
	uint32 FirstInstance;
};

struct FWebCmdDrawIndirect : TWebCommand<EWebCommand::DrawIndirect>
{
	FWebGpuBuffer* IndexBuffer;
	WGPUIndexFormat IndexFormat;
	FWebGpuBuffer* ArgumentBuffer;
	uint32 ArgumentOffset;
};

struct FWebCmdDispatch : TWebCommand<EWebCommand::Dispatch>
{
	uint32 X, Y, Z;
};

struct FWebCmdDispatchIndirect : TWebCommand<EWebCommand::DispatchIndirect>
{
	FWebGpuBuffer* ArgumentBuffer;
	uint32 ArgumentOffset;
};

struct FWebCmdCopyBuffer : TWebCommand<EWebCommand::CopyBuffer>
{
	FWebGpuBuffer* Source;
	uint64 SourceOffset;
	FWebGpuBuffer* Dest;
	uint64 DestOffset;
	uint64 NumBytes;
};

struct FWebCmdCopyTexture : TWebCommand<EWebCommand::CopyTexture>
{
	FWebGpuTexture* Source;
	FWebGpuTexture* Dest;
	FRHICopyTextureInfo Info;
};

struct FWebCmdCopyToStaging : TWebCommand<EWebCommand::CopyToStaging>
{
	FWebGpuBuffer* Source;
	FWebGpuBuffer* Staging;
	// Offset is 4-byte aligned; the requested bytes start Lead bytes into the staging buffer
	uint32 Offset;
	uint32 Lead;
	uint32 NumBytes;
	uint64 Generation;
};

// Data is heap memory the replay frees
struct FWebCmdUploadBuffer : TWebCommand<EWebCommand::UploadBuffer>
{
	FWebGpuBuffer* Buffer;
	uint32 Offset;
	uint32 NumBytes;
	uint8* Data;
	// Every byte later commands may read is written, so a buffer still referenced by recorded commands may take a new handle
	bool bDiscard;
	UE::WebRHI::EWebUploadSource Source;
};

struct FWebCmdUploadTexture : TWebCommand<EWebCommand::UploadTexture>
{
	FWebGpuTexture* Texture;
	uint32 MipIndex;
	uint32 OriginX, OriginY, OriginZ;
	uint32 Width, Height, Depth;
	uint32 BytesPerRow;
	uint32 RowsPerImage;
	uint8* Data;
};

struct FWebCmdClearUAV : TWebCommand<EWebCommand::ClearUAV>
{
	FWebBindingSource Target;
	FVector4f FloatValues;
	FUintVector4 UintValues;
	bool bFloat;
};

struct FWebCmdWriteFence : TWebCommand<EWebCommand::WriteFence>
{
	FWebGpuFence* Fence;
	uint64 Generation;
};

struct FWebCmdQuery : TWebCommand<EWebCommand::BeginQuery>
{
	FWebGpuQuery* Query;
	uint64 Generation;
};

struct FWebCmdEndQuery : TWebCommand<EWebCommand::EndQuery>
{
	FWebGpuQuery* Query;
};

struct FWebCmdRetireUniform : TWebCommand<EWebCommand::RetireUniform>
{
	FWebUniformRegion Region;
};

// Deleted in stream order, after the commands recorded before it
struct FWebCmdDeleteBuffer : TWebCommand<EWebCommand::DeleteBuffer>
{
	FWebGpuBuffer* Buffer;
};

struct FWebCmdPresent : TWebCommand<EWebCommand::Present>
{
	FWebGpuViewport* Viewport;
	bool bIsLockedToVsync;
};

// A context's recorded commands, replayed in order on the executor
class FWebCommandStream
{
public:
	template <typename T>
	T& Add(uint32 PayloadBytes = 0)
	{
		const uint32 Size = Align(uint32(sizeof(T)) + PayloadBytes, 16u);
		const int64 Offset = Data.AddUninitialized(Size);
		T* Command = new (Data.GetData() + Offset) T();
		Command->Type = T::StaticType;
		Command->Size = Size;
		return *Command;
	}

	template <typename T>
	static uint8* GetPayload(T& Command)
	{
		return reinterpret_cast<uint8*>(&Command + 1);
	}

	bool IsEmpty() const { return Data.IsEmpty(); }
	TArray<uint8, TAlignedHeapAllocator<16>>& GetData() { return Data; }

private:
	TArray<uint8, TAlignedHeapAllocator<16>> Data;
};

struct FWebRHIPlatformCommandList : public IRHIPlatformCommandList
{
	FWebCommandStream Stream;
	UE::RHI::GPUProfiler::FEvent::FStats Stats;
	bool bImmediateContext = false;
};

struct FWebGpuFence
{
	// The submission serial whose completion signals the fence, or MAX_uint64 while unwritten
	std::atomic<uint64> Serial = MAX_uint64;
	// Bumped by Clear and by each write at top of pipe: only the latest write sets Serial
	std::atomic<uint64> Generation = 0;
	// Staging read-backs of copies recorded before the fence that have not landed yet: the fence signals only after them
	TSharedRef<FWebFenceReads> Reads = MakeShared<FWebFenceReads>();
};

struct FWebGpuQuery
{
	ERenderQueryType Type = RQT_Occlusion;
	std::atomic<uint64> Result = 0;
	// Bumped at top of pipe by each use: a use is submitted, then ready, once these reach its generation
	std::atomic<uint64> Generation = 1;
	std::atomic<uint64> SubmittedGeneration = 0;
	std::atomic<uint64> ReadyGeneration = 0;
	// Executor: run when the result lands
	TArray<TUniqueFunction<void()>> Waiters;
	// Executor: map callbacks still holding the query, and whether its owner released it meanwhile
	uint32 PendingReadbacks = 0;
	bool bReleased = false;

	bool IsSubmitted() const { return SubmittedGeneration.load() == Generation.load(); }
	bool IsReady() const { return ReadyGeneration.load() == Generation.load(); }

	// Stores the result of the use with this generation; false when a later use has begun since
	bool SetResult(uint64 UseGeneration, uint64 UseResult)
	{
		if (Generation.load() != UseGeneration)
		{
			return false;
		}

		Result.store(UseResult);
		ReadyGeneration.store(UseGeneration);
		return Generation.load() == UseGeneration;
	}
};
