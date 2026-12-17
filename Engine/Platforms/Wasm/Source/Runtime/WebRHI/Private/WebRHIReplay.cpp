// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WebRHIReplay.h"
#include "RenderTimer.h"
#include "WebRHIQueue.h"
#include "WebRHIShaders.h"
#include "WebRHIViewport.h"
#include "Hash/CityHash.h"
#include "HAL/Event.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"

namespace UE::WebRHI
{
	static uint64 GReplayCycles = 0;
	static uint64 GSubmitCycles = 0;
	static uint64 GPresentCycles = 0;

	static void LogReplayOnce(const FString& Message)
	{
		static TSet<FString> Logged;
		bool bAlreadyLogged = false;
		Logged.Add(Message, &bAlreadyLogged);
		if (!bAlreadyLogged)
		{
			UE_LOGF(LogWebRHI, Error, "%ls", *Message);
		}
	}

	WGPUTexture GetTextureHandle(FWebGpuTexture* Texture)
	{
		if (Texture->Viewport)
		{
			return Texture->Viewport->BackTexture;
		}
		return Texture->Handle;
	}

	// Per-encoder uniform data (packed globals, typed-buffer format codes), written by one queue write per page before the submit
	class FTransientUniforms
	{
	public:
		static constexpr uint32 PageSize = 256 * 1024;

		FWebUniformRegion Allocate(const void* Data, uint32 NumBytes, uint32 BindSize)
		{
			const uint32 Alignment = GetUniformAlignment();
			const uint32 Size = Align(FMath::Max(NumBytes, BindSize), 16u);
			if (!Current || Align(Current->Used, Alignment) + Size > PageSize)
			{
				Current = Free.Num() > 0 ? Free.Pop(EAllowShrinking::No) : CreatePage();
				Current->Used = 0;
				InUse.Add(Current);
			}
			const uint32 Offset = Align(Current->Used, Alignment);
			FMemory::Memcpy(Current->Shadow.GetData() + Offset, Data, NumBytes);
			FMemory::Memzero(Current->Shadow.GetData() + Offset + NumBytes, Size - NumBytes);
			Current->Used = Offset + Size;

			FWebUniformRegion Region;
			Region.Page = Current->Buffer.Get();
			Region.Offset = Offset;
			Region.Size = Size;
			return Region;
		}

		void Flush(uint64 Serial)
		{
			for (FPage* Page : InUse)
			{
				wgpuQueueWriteBuffer(GetDevice().Queue, Page->Buffer->Handle, 0, Page->Shadow.GetData(), Align(Page->Used, 4u));
				CountUpload(EWebUploadSource::TransientUniforms, Align(Page->Used, 4u));
				GetQueue().OnCompleted(Serial, [this, Page]() { Free.Add(Page); });
			}
			InUse.Reset();
			Current = nullptr;
		}

		void Release()
		{
			for (const TUniquePtr<FPage>& Page : Pages)
			{
				Page->Buffer.Reset();
				Page->Shadow.Empty();
			}
		}

	private:
		struct FPage
		{
			TUniquePtr<FWebGpuBuffer> Buffer;
			TArray<uint8> Shadow;
			uint32 Used = 0;
		};

		FPage* CreatePage()
		{
			FPage* Page = Pages.Add_GetRef(MakeUnique<FPage>()).Get();
			Page->Buffer = MakeUnique<FWebGpuBuffer>();
			Page->Buffer->Size = PageSize;
			WGPUBufferDescriptor Desc = WGPU_BUFFER_DESCRIPTOR_INIT;
			Desc.label = { "WebRHITransientUniforms", WGPU_STRLEN };
			Desc.size = PageSize;
			Desc.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
			Page->Buffer->Handle = wgpuDeviceCreateBuffer(GetDevice().Device, &Desc);
			Page->Shadow.SetNumZeroed(PageSize);
			return Page;
		}

		TArray<TUniquePtr<FPage>> Pages;
		FPage* Current = nullptr;
		TArray<FPage*> InUse;
		TArray<FPage*> Free;
	};

	struct FStageBindings
	{
		TArray<FWebUniformRegion> UniformBuffers;
		TArray<FWebBindingSource> SRVs;
		TArray<FWebBindingSource> UAVs;
		TArray<FWebGpuSampler*> Samplers;
		TArray<uint8> PackedGlobals;
		bool bDirty = true;

		template <typename T>
		static T& At(TArray<T>& Array, int32 Index)
		{
			if (Index >= Array.Num())
			{
				Array.SetNumZeroed(Index + 1);
			}
			return Array[Index];
		}

		template <typename T>
		static T Get(const TArray<T>& Array, int32 Index)
		{
			return Index < Array.Num() ? Array[Index] : T();
		}

		void Reset()
		{
			UniformBuffers.Reset();
			SRVs.Reset();
			UAVs.Reset();
			Samplers.Reset();
			PackedGlobals.Reset();
			bDirty = true;
		}
	};

	struct FCachedBindGroup
	{
		WGPUBindGroup Group = nullptr;
		TArray<uint64> Key;
		uint64 LastUsedFrame = 0;
	};

	struct FBoundGroup
	{
		WGPUBindGroup Group = nullptr;
		TArray<uint32, TInlineAllocator<8>> DynamicOffsets;
	};

	struct FWebEncoderQuery
	{
		FWebGpuQuery* Query = nullptr;
		uint64 Generation = 0;
		// Ended early by a render pass split: it counts only part of its draws, so it reads as visible
		bool bForceVisible = false;
	};

	class FReplay
	{
	public:
		void Execute(FWebCommandStream& Stream, bool bImmediateContext);
		void EndFrame();
		void Shutdown();

	private:
		void BeginStream(bool bImmediateContext);
		void EnsureEncoder();
		void Submit();
		void EndComputePass();
		void EndRenderSegment();
		enum class EEncoderCommand : uint8
		{
			UploadBuffer,
			UploadTexture,
			ClearUAV,
			CopyTexture,
			CopyBuffer,
			CopyToStaging,
			Num
		};
		void PrepareEncoderCommand(EEncoderCommand Kind);
		bool HasPendingPassLoad() const { return bInRHIPass && !RenderPass && !bResume; }
		void LogFrameStats();
		void BeginRenderSegment();
		void WriteFence(FWebGpuFence* Fence, uint64 Generation);
		void EnsureRenderSegment();
		void EnsureComputePass();
		bool ScanForSplits(const uint8* Cursor, const uint8* End) const;

		// False when a bind group could not be built: the draw or dispatch is skipped (and counted)
		bool ApplyGraphics(WGPUIndexFormat StripIndexFormat);
		bool ApplyCompute();
		void ComputeOverrides(FWebGpuShader* Shader, EWebStage Stage, FWebBindingOverrides& Out);
		bool BuildBindGroup(FWebGpuShader* Shader, EWebStage Stage, WGPUBindGroupLayout Layout, TConstArrayView<uint8> Overrides, FBoundGroup& Out);
		WGPUTextureView GetDummyTexture(const FWebShaderBinding& Binding, EWebTextureSampleType SampleType);
		FWebGpuBuffer* GetDummyBuffer(EWebBufferKind Kind);
		void Stamp(FWebGpuBuffer* Buffer) { if (Buffer) { Buffer->EncoderStamp = EncoderSerial; } }
		void Stamp(FWebGpuTexture* Texture) { if (Texture) { Texture->EncoderStamp = EncoderSerial; } }

		void UploadBuffer(FWebCmdUploadBuffer& Cmd);
		void UploadTexture(FWebCmdUploadTexture& Cmd);
		void ClearUAV(FWebCmdClearUAV& Cmd);
		void FillBuffer(FWebGpuBuffer* Buffer, uint32 Offset, uint32 Size, TConstArrayView<uint8> Pattern);
		void CopyBufferUnaligned(const FWebCmdCopyBuffer& Cmd);
		void DispatchByteRange(WGPUComputePipeline Pipeline, TConstArrayView<WGPUBindGroupEntry> Entries, FUintPoint Groups);
		void CopyTexture(FWebCmdCopyTexture& Cmd);
		void BeginQuery(FWebGpuQuery* Query, uint64 Generation);
		void EndQuery(FWebGpuQuery* Query);
		void EndActiveQuery();
		void ResolveQueries();
		WGPUBuffer GetCopyScratch(uint64 Size);

		WGPUCommandEncoder Encoder = nullptr;
		uint64 EncoderSerial = 0;
		WGPURenderPassEncoder RenderPass = nullptr;
		WGPUComputePassEncoder ComputePass = nullptr;

		FWebCmdBeginRenderPass Pass;
		FWebPassSignature PassSignature;
		bool bInRHIPass = false;
		bool bSegmentOpen = false;
		bool bResume = false;
		bool bMaySplit = false;

		struct FVertexStream
		{
			FWebGpuBuffer* Buffer = nullptr;
			uint32 Offset = 0;
		};

		struct FBindingState
		{
			FStageBindings Stages[uint32(EWebStage::Num)];
			FWebGpuGraphicsPipeline* GraphicsPipeline = nullptr;
			FWebGpuComputePipeline* ComputePipeline = nullptr;
			FVertexStream VertexStreams[MaxVertexElementCount];
			FWebCmdSetViewport Viewport = {};
			FWebCmdSetScissor Scissor = {};
			bool bViewportSet = false;
			uint32 StencilRef = 0;
			FLinearColor BlendFactor = FLinearColor::White;

			void Reset();
		};
		FBindingState ImmediateState;
		FBindingState ParallelState;
		FBindingState* State = &ImmediateState;

		WGPURenderPipeline AppliedRenderPipeline = nullptr;
		WGPUComputePipeline AppliedComputePipeline = nullptr;
		FBoundGroup AppliedGroups[2];
		bool bGroupsDirty = true;
		uint32 DirtyVertexStreams = ~0u;
		WGPUBuffer AppliedIndexBuffer = nullptr;
		WGPUIndexFormat AppliedIndexFormat = WGPUIndexFormat_Undefined;
		bool bViewportDirty = true;
		bool bStencilDirty = true;
		bool bBlendDirty = true;

		FTransientUniforms Transient;

		struct FStats
		{
			uint32 Frames = 0;
			uint64 Draws = 0;
			uint64 Dispatches = 0;
			uint64 Resumes = 0;
			uint64 QueueUploads = 0;
			uint64 Renames = 0;
			uint64 GameThreadCycles = 0;
			uint64 RenderThreadCycles = 0;
			uint64 RHIThreadCycles = 0;
			uint64 GatheredBindings = 0;
			uint64 GatherFailures = 0;
			uint64 SkippedDraws = 0;
			uint64 EncoderCommands[uint32(EEncoderCommand::Num)] = {};
			uint64 InsidePass[uint32(EEncoderCommand::Num)] = {};
		};
		FStats Stats;

		static constexpr uint32 MaxOcclusionQueries = 4096;
		WGPUQuerySet OcclusionSet = nullptr;
		bool bSegmentHasQueries = false;
		TArray<FWebEncoderQuery> EncoderQueries;
		// The EncoderQueries entry whose occlusion query is open in RenderPass
		int32 ActiveQuery = INDEX_NONE;
		WGPUBuffer CopyScratch = nullptr;
		uint64 CopyScratchSize = 0;
		struct FStagingCopy
		{
			TSharedPtr<FWebStagingShadow> Shadow;
			FWebStagingRead Read;
		};
		// Copies into staging buffers recorded in the open encoder: its submission starts their read-backs
		TArray<FStagingCopy> StagingCopies;

		TMap<uint64, FCachedBindGroup> BindGroups;
		uint64 Frame = 0;
		TMap<uint64, WGPUTextureView> DummyTextures;
		TArray<WGPUTexture> DummyTextureHandles;
		FWebGpuBuffer* DummyBuffer = nullptr;
		FWebGpuBuffer* DummyWritableBuffer = nullptr;
		WGPUSampler DummySamplers[3] = {};
		WGPUComputePipeline FillPipeline = nullptr;
		WGPUComputePipeline CopyPipeline = nullptr;
	};

	static std::atomic<uint64> GCompletedPresents = 0;

	static FEvent* GetPresentEvent()
	{
		const bool bIsManualReset = false;
		static FEvent* Event = FPlatformProcess::GetSynchEventFromPool(bIsManualReset);
		return Event;
	}

	uint64 GetCompletedPresents()
	{
		return GCompletedPresents.load();
	}

	void WaitForPresents(uint64 Count)
	{
		while (GCompletedPresents.load() < Count)
		{
			GetPresentEvent()->Wait();
		}
	}

	static FReplay& GetReplay()
	{
		static FReplay Replay;
		return Replay;
	}

	void FReplay::FBindingState::Reset()
	{
		for (FStageBindings& Stage : Stages)
		{
			Stage.Reset();
		}
		GraphicsPipeline = nullptr;
		ComputePipeline = nullptr;
		FMemory::Memzero(VertexStreams);
		Viewport = {};
		Scissor = {};
		bViewportSet = false;
		StencilRef = 0;
		BlendFactor = FLinearColor::White;
	}

	void FReplay::BeginStream(bool bImmediateContext)
	{
		State = bImmediateContext ? &ImmediateState : &ParallelState;
		if (!bImmediateContext)
		{
			State->Reset();
		}

		for (FStageBindings& Stage : State->Stages)
		{
			Stage.bDirty = true;
		}

		AppliedRenderPipeline = nullptr;
		AppliedComputePipeline = nullptr;
		bGroupsDirty = true;
		DirtyVertexStreams = ~0u;
		bViewportDirty = true;
		bStencilDirty = true;
		bBlendDirty = true;
		bInRHIPass = false;
		bSegmentOpen = false;
		bResume = false;
	}

	void FReplay::EnsureEncoder()
	{
		if (!Encoder)
		{
			Encoder = wgpuDeviceCreateCommandEncoder(GetDevice().Device, nullptr);
			EncoderSerial = GetQueue().GetPendingSerial();
		}
	}

	void FReplay::EndComputePass()
	{
		if (ComputePass)
		{
			wgpuComputePassEncoderEnd(ComputePass);
			wgpuComputePassEncoderRelease(ComputePass);
			ComputePass = nullptr;
			AppliedComputePipeline = nullptr;
			bGroupsDirty = true;
		}
	}

	void FReplay::EndRenderSegment()
	{
		if (RenderPass)
		{
			EndActiveQuery();
			wgpuRenderPassEncoderEnd(RenderPass);
			wgpuRenderPassEncoderRelease(RenderPass);
			RenderPass = nullptr;
			bSegmentOpen = false;
			bResume = true;
			AppliedRenderPipeline = nullptr;
			AppliedIndexBuffer = nullptr;
			bGroupsDirty = true;
			DirtyVertexStreams = ~0u;
			bViewportDirty = true;
			bStencilDirty = true;
			bBlendDirty = true;
		}
	}

	// Copies, clears and in-order uploads are encoder commands: the render pass they interrupt resumes at its next draw (CL 60075306)
	void FReplay::PrepareEncoderCommand(EEncoderCommand Kind)
	{
		EnsureEncoder();
		EndComputePass();
		++Stats.EncoderCommands[uint32(Kind)];
		if (bInRHIPass)
		{
			++Stats.InsidePass[uint32(Kind)];
		}

		// The pass's load operations run before a command that can touch its attachments, as they would at the start of the RHI pass
		const bool bCanTouchAttachments = Kind == EEncoderCommand::UploadTexture || Kind == EEncoderCommand::CopyTexture || Kind == EEncoderCommand::ClearUAV;
		if (bCanTouchAttachments && HasPendingPassLoad())
		{
			BeginRenderSegment();
		}

		EndRenderSegment();
	}

	static TAutoConsoleVariable<int32> CVarStatsInterval(
		TEXT("WebRHI.CopyStatsInterval"),
		300,
		TEXT("Every this many presents, logs the encoder copies, clears and uploads WebRHI recorded, and how many fell inside render passes (0: off)"));

	void FReplay::LogFrameStats()
	{
		const int32 Interval = CVarStatsInterval.GetValueOnAnyThread();
		Stats.GameThreadCycles += GGameThreadTime;
		Stats.RenderThreadCycles += GRenderThreadTime;
		Stats.RHIThreadCycles += GRHIThreadTime;
		if (Interval <= 0 || ++Stats.Frames < uint32(Interval))
		{
			return;
		}
		static const TCHAR* Names[] = { TEXT("buffer uploads"), TEXT("texture uploads"), TEXT("UAV clears"), TEXT("texture copies"), TEXT("buffer copies"), TEXT("staging copies") };
		static_assert(UE_ARRAY_COUNT(Names) == uint32(EEncoderCommand::Num));
		TStringBuilder<512> Line;
		Line.Appendf(TEXT("%u frames: %llu draws, %llu dispatches, %llu pass resumes; queue uploads %llu, renames %llu; encoder commands (inside a render pass):"),
			Stats.Frames, Stats.Draws, Stats.Dispatches, Stats.Resumes, Stats.QueueUploads, Stats.Renames);
		for (uint32 Index = 0; Index < uint32(EEncoderCommand::Num); ++Index)
		{
			Line.Appendf(TEXT(" %s %llu (%llu)"), Names[Index], Stats.EncoderCommands[Index], Stats.InsidePass[Index]);
		}
		const FWebBufferPoolStats Pool = GetBufferPoolStats();
		Line.Appendf(TEXT("; gathered bindings %llu, gather failures %llu, skipped draws and dispatches %llu; read-only pool: %u chunks, %u buffers, %llu KB used of %llu KB (slack %llu KB, fragmentation %.1f%%), %u dedicated, %u over budget"),
			Stats.GatheredBindings, Stats.GatherFailures, Stats.SkippedDraws, Pool.Chunks, Pool.Buffers, Pool.UsedBytes >> 10, Pool.ChunkBytes >> 10, (Pool.ChunkBytes - Pool.UsedBytes) >> 10,
			Pool.FreeBytes > 0 ? 100.0 * double(Pool.FragmentedBytes) / double(Pool.FreeBytes) : 0.0, Pool.Dedicated, Pool.OverBudget);
		const FWebMadeAheadStats MadeAhead = ConsumeMadeAheadStats();
		Line.Appendf(TEXT("; shader modules %llu (%.2f ms), pipelines requested ahead %llu (%.2f ms), being made ahead %d, made at draw time %llu"),
			MadeAhead.NumModules, MadeAhead.ModuleCycles * FPlatformTime::GetSecondsPerCycle64() * 1000.0, MadeAhead.Num, MadeAhead.Cycles * FPlatformTime::GetSecondsPerCycle64() * 1000.0,
			GetNumPendingPipelines(), ConsumeNumLatePipelines());
		UE_LOGF(LogWebRHI, Log, "Copy stats, %ls", Line.ToString());
		{
			uint64 Bytes[uint32(EWebUploadSource::Num)];
			uint64 Calls[uint32(EWebUploadSource::Num)];
			ConsumeUploadStats(Bytes, Calls);
			uint64 Total = 0;
			for (uint64 SourceBytes : Bytes)
			{
				Total += SourceBytes;
			}
			TStringBuilder<512> Uploads;
			Uploads.Appendf(TEXT("%u frames: %.1f KB per frame"), Stats.Frames, double(Total) / 1024.0 / Stats.Frames);
			for (uint32 Index = 0; Index < uint32(EWebUploadSource::Num); ++Index)
			{
				if (Calls[Index] > 0)
				{
					Uploads.Appendf(TEXT("; %s %.1f KB in %.1f calls"), GetUploadSourceName(EWebUploadSource(Index)), double(Bytes[Index]) / 1024.0 / Stats.Frames, double(Calls[Index]) / Stats.Frames);
				}
			}
			UE_LOGF(LogWebRHI, Log, "Upload bytes, %ls", Uploads.ToString());
		}
		const double MsPerFrame = FPlatformTime::GetSecondsPerCycle64() * 1000.0 / Stats.Frames;
		const double MsPerFrame32 = FPlatformTime::GetSecondsPerCycle() * 1000.0 / Stats.Frames;
		const uint64 ExecutorCycles = GetExecutor().ConsumeBusyCycles();
		const uint64 DrivenRHIThreadCycles = GetExecutor().ConsumeRHIThreadCycles();
		const double RHIThreadMs = GetExecutor().DrivesRHIThread() ? DrivenRHIThreadCycles * MsPerFrame : Stats.RHIThreadCycles * MsPerFrame32;
		UE_LOGF(LogWebRHI, Log, "Thread times, ms per frame over %u frames: game %.2f, render %.2f, RHI thread (recording) %.2f, executor replay %.2f (of which surface texture acquire %.2f, present-time submit %.2f, present %.2f), executor busy %.2f; device thread wakes %.1f per frame, longest %.2f ms",
			Stats.Frames, Stats.GameThreadCycles * MsPerFrame32, Stats.RenderThreadCycles * MsPerFrame32, RHIThreadMs,
			GReplayCycles * MsPerFrame, GSurfaceAcquireCycles * MsPerFrame, GSubmitCycles * MsPerFrame, GPresentCycles * MsPerFrame, ExecutorCycles * MsPerFrame,
			double(GetExecutor().ConsumeNumDrains()) / Stats.Frames, GetExecutor().ConsumeLongestDrainCycles() * FPlatformTime::GetSecondsPerCycle64() * 1000.0);
		GReplayCycles = 0;
		GSubmitCycles = 0;
		GPresentCycles = 0;
		GSurfaceAcquireCycles = 0;
		Stats = FStats();
	}

	bool FReplay::ScanForSplits(const uint8* Cursor, const uint8* End) const
	{
		while (Cursor < End)
		{
			const FWebCommandHeader* Header = reinterpret_cast<const FWebCommandHeader*>(Cursor);
			switch (Header->Type)
			{
			case EWebCommand::EndRenderPass:
				return false;
			case EWebCommand::UploadBuffer:
			case EWebCommand::UploadTexture:
			case EWebCommand::CopyBuffer:
			case EWebCommand::CopyTexture:
			case EWebCommand::CopyToStaging:
			case EWebCommand::ClearUAV:
			case EWebCommand::Dispatch:
			case EWebCommand::DispatchIndirect:
				return true;
			default:
				break;
			}
			Cursor += Header->Size;
		}
		return false;
	}

	static void ReadStagingAsync(const TSharedPtr<FWebStagingShadow>& Shadow, FWebStagingRead&& Read)
	{
		if (Shadow->bIsMapping)
		{
			if (Shadow->Queued.Buffer)
			{
				Read.Fences.Append(MoveTemp(Shadow->Queued.Fences));
				wgpuBufferRelease(Shadow->Queued.Buffer);
				--Shadow->NumPendingReads;
			}

			Shadow->Queued = MoveTemp(Read);
			return;
		}

		Shadow->bIsMapping = true;
		const WGPUBuffer Buffer = Read.Buffer;
		const uint64 Lead = Read.Lead;
		const uint64 NumBytes = FMath::Min<uint64>(Read.NumBytes, Shadow->Data.Num() - Read.Lead);
		uint8* Out = Shadow->Data.GetData();
		MapAndReadAsync(Buffer, Lead, NumBytes, Out, [Shadow, Read = MoveTemp(Read)](bool bMapped)
		{
			if (bMapped)
			{
				Shadow->Valid = Read.Generation;
			}

			wgpuBufferRelease(Read.Buffer);
			Shadow->bIsMapping = false;
			--Shadow->NumPendingReads;
			for (const TSharedRef<FWebFenceReads>& Fence : Read.Fences)
			{
				if (--Fence->Pending == 0)
				{
					for (TUniqueFunction<void()>& Waiter : TArray<TUniqueFunction<void()>>(MoveTemp(Fence->Waiters)))
					{
						Waiter();
					}
				}
			}

			if (Shadow->Queued.Buffer)
			{
				FWebStagingRead Next = MoveTemp(Shadow->Queued);
				Shadow->Queued = FWebStagingRead();
				ReadStagingAsync(Shadow, MoveTemp(Next));
				return;
			}

			if (Shadow->NumPendingReads == 0)
			{
				for (TUniqueFunction<void()>& Waiter : TArray<TUniqueFunction<void()>>(MoveTemp(Shadow->Waiters)))
				{
					Waiter();
				}
			}
		});
	}

	void FReplay::WriteFence(FWebGpuFence* Fence, uint64 Generation)
	{
		for (FStagingCopy& Copy : StagingCopies)
		{
			Copy.Read.Fences.Add(Fence->Reads);
		}

		Fence->Reads->Pending += StagingCopies.Num();

		if (Generation == Fence->Generation.load())
		{
			Fence->Serial = EncoderSerial;
			if (Generation != Fence->Generation.load())
			{
				uint64 Written = EncoderSerial;
				Fence->Serial.compare_exchange_strong(Written, MAX_uint64);
			}
		}
	}

	void FReplay::BeginRenderSegment()
	{
		check(bInRHIPass && !RenderPass);
		EnsureEncoder();
		EndComputePass();

		WGPURenderPassColorAttachment Colors[MaxSimultaneousRenderTargets];
		for (uint32 Index = 0; Index < Pass.NumColors; ++Index)
		{
			const FWebColorAttachment& Source = Pass.Colors[Index];
			const bool bShouldClearOtherSlices = !bResume && Source.bHasAllSlices && Source.Load == WGPULoadOp_Clear;
			if (bShouldClearOtherSlices)
			{
				const bool b3D = Source.Texture->Dimension == WGPUTextureDimension_3D;
				const uint32 NumSlices = b3D ? Source.Texture->GetMipDepth(Source.MipIndex) : Source.Texture->NumLayers;
				for (uint32 Slice = 1; Slice < NumSlices; ++Slice)
				{
					WGPURenderPassColorAttachment SliceAttachment = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
					SliceAttachment.view = Source.Texture->GetRenderTargetView(Source.MipIndex, Slice, Source.bSrgb);
					if (b3D)
					{
						SliceAttachment.depthSlice = Slice;
					}

					SliceAttachment.loadOp = WGPULoadOp_Clear;
					SliceAttachment.storeOp = WGPUStoreOp_Store;
					SliceAttachment.clearValue = { Source.ClearColor.R, Source.ClearColor.G, Source.ClearColor.B, Source.ClearColor.A };
					WGPURenderPassDescriptor SliceDesc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
					SliceDesc.colorAttachmentCount = 1;
					SliceDesc.colorAttachments = &SliceAttachment;
					WGPURenderPassEncoder ClearPass = wgpuCommandEncoderBeginRenderPass(Encoder, &SliceDesc);
					wgpuRenderPassEncoderEnd(ClearPass);
					wgpuRenderPassEncoderRelease(ClearPass);
				}
			}

			WGPURenderPassColorAttachment& Attachment = Colors[Index];
			Attachment = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
			Attachment.view = Source.Texture->GetRenderTargetView(Source.MipIndex, Source.Slice, Source.bSrgb);
			if (Source.Texture->Dimension == WGPUTextureDimension_3D)
			{
				Attachment.depthSlice = Source.Slice;
			}
			Attachment.resolveTarget = Source.Resolve ? Source.Resolve->GetRenderTargetView(Source.MipIndex, Source.Slice, Source.bSrgb) : nullptr;
			Attachment.loadOp = bResume ? WGPULoadOp_Load : Source.Load;
			Attachment.storeOp = bMaySplit ? WGPUStoreOp_Store : Source.Store;
			Attachment.clearValue = { Source.ClearColor.R, Source.ClearColor.G, Source.ClearColor.B, Source.ClearColor.A };
			Stamp(Source.Texture);
			Stamp(Source.Resolve);
		}

		WGPURenderPassDepthStencilAttachment Depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
		// The browser's binding rejects the undefined (NaN) clear value even where it is unused
		Depth.depthClearValue = 0.0f;
		if (Pass.Depth)
		{
			FWebTextureViewDesc Desc;
			Desc.Format = Pass.Depth->Format;
			Desc.BaseMip = uint8(Pass.DepthMip);
			Desc.BaseLayer = uint16(Pass.DepthSlice);
			Depth.view = Pass.Depth->GetView(Desc);
			Depth.depthReadOnly = Pass.bDepthReadOnly;
			Depth.stencilReadOnly = Pass.bStencilReadOnly || !Pass.Depth->bStencil;
			if (!Pass.bDepthReadOnly)
			{
				Depth.depthLoadOp = bResume ? WGPULoadOp_Load : Pass.DepthLoad;
				Depth.depthStoreOp = bMaySplit ? WGPUStoreOp_Store : Pass.DepthStore;
				Depth.depthClearValue = Pass.ClearDepth;
			}
			if (!Depth.stencilReadOnly)
			{
				Depth.stencilLoadOp = bResume ? WGPULoadOp_Load : Pass.StencilLoad;
				Depth.stencilStoreOp = bMaySplit ? WGPUStoreOp_Store : Pass.StencilStore;
				Depth.stencilClearValue = Pass.ClearStencil;
			}
			Stamp(Pass.Depth);
		}

		WGPURenderPassDescriptor Desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
		Desc.colorAttachmentCount = Pass.NumColors;
		Desc.colorAttachments = Colors;
		Desc.depthStencilAttachment = Pass.Depth ? &Depth : nullptr;
		bSegmentHasQueries = false;
		if (Pass.NumOcclusionQueries > 0)
		{
			if (!OcclusionSet)
			{
				WGPUQuerySetDescriptor SetDesc = WGPU_QUERY_SET_DESCRIPTOR_INIT;
				SetDesc.type = WGPUQueryType_Occlusion;
				SetDesc.count = MaxOcclusionQueries;
				OcclusionSet = wgpuDeviceCreateQuerySet(GetDevice().Device, &SetDesc);
			}
			Desc.occlusionQuerySet = OcclusionSet;
			bSegmentHasQueries = true;
		}
		RenderPass = wgpuCommandEncoderBeginRenderPass(Encoder, &Desc);
		bSegmentOpen = true;
		Stats.Resumes += bResume ? 1 : 0;
	}

	void FReplay::EnsureRenderSegment()
	{
		if (!RenderPass)
		{
			checkf(bInRHIPass, TEXT("WebRHI: a draw outside a render pass"));
			BeginRenderSegment();
		}
	}

	void FReplay::EnsureComputePass()
	{
		EnsureEncoder();
		checkf(!bInRHIPass, TEXT("WebRHI: a dispatch inside a render pass"));
		if (!ComputePass)
		{
			ComputePass = wgpuCommandEncoderBeginComputePass(Encoder, nullptr);
			AppliedComputePipeline = nullptr;
			bGroupsDirty = true;
		}
	}

	void FReplay::ComputeOverrides(FWebGpuShader* Shader, EWebStage Stage, FWebBindingOverrides& Out)
	{
		Out = Shader->Defaults;
		if (!Shader->bHasOverridableBindings)
		{
			return;
		}

		FStageBindings& Bindings = State->Stages[uint32(Stage)];
		const TConstArrayView<FWebShaderBinding> Table = Shader->Code.Bindings;
		bool bUnfilterable = false;
		for (int32 Index = 0; Index < Table.Num(); ++Index)
		{
			const FWebShaderBinding& Binding = Table[Index];
			if (EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::TypedBuffer))
			{
				const FWebBindingSource Source = FStageBindings::Get(Binding.BufferKind == EWebBufferKind::ReadOnlyStorage ? Bindings.SRVs : Bindings.UAVs, Binding.UEIndex);
				if (Source.FormatCode != 0 && Binding.StorageFormatOffset != UE::WebShaderCode::NoOffset)
				{
					Out[Index] = UE::WebShaderCode::PackTypedBufferFormat(Source.FormatCode);
				}
			}
			else if (Binding.Kind == EWebBindingKind::StorageTexture)
			{
				const FWebBindingSource Source = FStageBindings::Get(Bindings.UAVs, Binding.UEIndex);
				if (Source.TextureView && Source.TextureView->Texel != EWebTexelFormat::Unknown && Source.TextureView->Texel != Binding.StorageFormat)
				{
					Out[Index] = uint8(Source.TextureView->Texel);
					LogFormatFallback(*Shader, Index, Source.TextureView->Texel);
				}
			}
			else if (Binding.Kind == EWebBindingKind::SampledTexture && Binding.SampleType == EWebTextureSampleType::Float)
			{
				const FWebBindingSource Source = FStageBindings::Get(Bindings.SRVs, Binding.UEIndex);
				if (Source.TextureView && Source.TextureView->SampleType != EWebTextureSampleType::Float)
				{
					Out[Index] = uint8(EWebTextureSampleType::UnfilterableFloat);
					bUnfilterable = true;
				}
			}
		}
		if (bUnfilterable)
		{
			for (const FWebTextureSamplerPair& Pair : Shader->Code.Pairs)
			{
				if (Out[Pair.Texture] == uint8(EWebTextureSampleType::UnfilterableFloat) && Out[Pair.Sampler] == uint8(EWebSamplerBindingType::Filtering))
				{
					Out[Pair.Sampler] = uint8(EWebSamplerBindingType::NonFiltering);
				}
			}
		}
	}

	FWebGpuBuffer* FReplay::GetDummyBuffer(EWebBufferKind Kind)
	{
		const bool bIsWritable = Kind == EWebBufferKind::Storage;
		FWebGpuBuffer*& Buffer = bIsWritable ? DummyWritableBuffer : DummyBuffer;
		if (!Buffer)
		{
			Buffer = new FWebGpuBuffer();
			Buffer->Size = 64 * 1024;
			WGPUBufferDescriptor Desc = WGPU_BUFFER_DESCRIPTOR_INIT;
			Desc.label = { bIsWritable ? "WebRHIUnboundWritableResource" : "WebRHIUnboundResource", WGPU_STRLEN };
			Desc.size = Buffer->Size;
			Desc.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
			Buffer->Handle = wgpuDeviceCreateBuffer(GetDevice().Device, &Desc);
		}

		return Buffer;
	}

	WGPUTextureView FReplay::GetDummyTexture(const FWebShaderBinding& Binding, EWebTextureSampleType SampleType)
	{
		const uint64 Key = uint64(Binding.ViewDimension) | (uint64(SampleType) << 8) | (uint64(EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::Multisampled)) << 16);
		if (WGPUTextureView* Found = DummyTextures.Find(Key))
		{
			return *Found;
		}
		WGPUTextureFormat Format = WGPUTextureFormat_RGBA8Unorm;
		switch (SampleType)
		{
		case EWebTextureSampleType::Uint: Format = WGPUTextureFormat_R32Uint; break;
		case EWebTextureSampleType::Sint: Format = WGPUTextureFormat_R32Sint; break;
		case EWebTextureSampleType::Depth: Format = WGPUTextureFormat_Depth32Float; break;
		case EWebTextureSampleType::UnfilterableFloat: Format = WGPUTextureFormat_R32Float; break;
		default: break;
		}
		const bool bCube = Binding.ViewDimension == EWebTextureViewDimension::Cube || Binding.ViewDimension == EWebTextureViewDimension::CubeArray;
		const bool b3D = Binding.ViewDimension == EWebTextureViewDimension::D3;
		const bool bMultisampled = EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::Multisampled);
		WGPUTextureDescriptor Desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
		Desc.label = { "WebRHIUnboundTexture", WGPU_STRLEN };
		Desc.usage = WGPUTextureUsage_TextureBinding | (bMultisampled ? WGPUTextureUsage_RenderAttachment : WGPUTextureUsage_None);
		Desc.dimension = b3D ? WGPUTextureDimension_3D : (Binding.ViewDimension == EWebTextureViewDimension::D1 ? WGPUTextureDimension_1D : WGPUTextureDimension_2D);
		Desc.size = { 1, 1, bCube ? 6u : 1u };
		Desc.format = Format;
		Desc.sampleCount = bMultisampled ? 4 : 1;
		WGPUTexture Texture = wgpuDeviceCreateTexture(GetDevice().Device, &Desc);
		DummyTextureHandles.Add(Texture);
		WGPUTextureViewDescriptor ViewDesc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
		switch (Binding.ViewDimension)
		{
		case EWebTextureViewDimension::D1: ViewDesc.dimension = WGPUTextureViewDimension_1D; break;
		case EWebTextureViewDimension::D2Array: ViewDesc.dimension = WGPUTextureViewDimension_2DArray; break;
		case EWebTextureViewDimension::Cube: ViewDesc.dimension = WGPUTextureViewDimension_Cube; break;
		case EWebTextureViewDimension::CubeArray: ViewDesc.dimension = WGPUTextureViewDimension_CubeArray; break;
		case EWebTextureViewDimension::D3: ViewDesc.dimension = WGPUTextureViewDimension_3D; break;
		default: ViewDesc.dimension = WGPUTextureViewDimension_2D; break;
		}
		WGPUTextureView View = wgpuTextureCreateView(Texture, &ViewDesc);
		DummyTextures.Add(Key, View);
		return View;
	}

	bool FReplay::BuildBindGroup(FWebGpuShader* Shader, EWebStage Stage, WGPUBindGroupLayout Layout, TConstArrayView<uint8> Overrides, FBoundGroup& Out)
	{
		FStageBindings& Bindings = State->Stages[uint32(Stage)];
		const TConstArrayView<FWebShaderBinding> Table = Shader->Code.Bindings;

		TArray<WGPUBindGroupEntry, TInlineAllocator<32>> Entries;
		TArray<uint64, TInlineAllocator<96>> Key;
		Key.Add(uint64(Layout));
		Out.DynamicOffsets.SetNumZeroed(Shader->NumDynamic);

		auto MissingBinding = [Shader](const FWebShaderBinding& Binding, const TCHAR* What)
		{
			LogReplayOnce(FString::Printf(TEXT("WebRHI: %s has no %s bound at @group(%u) @binding(%u) (UE index %u); an empty one is bound"), *Shader->Name, What, Binding.Group, Binding.Binding, Binding.UEIndex));
		};

		// Gathered arrays: each one's buffer becomes a heap, unless one already bound shares its GPU buffer (a pool chunk)
		FWebGpuBuffer* Heaps[UE::WebShaderCode::MaxGatherHeaps] = {};
		struct FHeapWindow
		{
			uint64 Begin = MAX_uint64;
			uint64 End = 0;
		};
		FHeapWindow Windows[UE::WebShaderCode::MaxGatherHeaps];
		TArray<FUintVector4, TInlineAllocator<8>> Ranges;
		if (Shader->NumGatherHeaps > 0)
		{
			uint32 NumHeaps = 0;
			for (const FWebShaderBinding& Binding : Table)
			{
				if (!EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::Gathered))
				{
					continue;
				}
				if (Ranges.Num() <= Binding.GatherSlot)
				{
					Ranges.SetNumZeroed(Binding.GatherSlot + 1);
				}
				const FWebBindingSource Source = FStageBindings::Get(Bindings.SRVs, Binding.UEIndex);
				if (!Source.Buffer)
				{
					MissingBinding(Binding, TEXT("gathered storage buffer"));
					continue;
				}
				uint32 Heap = 0;
				while (Heap < NumHeaps && Heaps[Heap]->Handle != Source.Buffer->Handle)
				{
					++Heap;
				}
				if (Heap == NumHeaps)
				{
					if (NumHeaps == FMath::Min<uint32>(Shader->NumGatherHeaps, UE::WebShaderCode::MaxGatherHeaps))
					{
						uint32 NumDedicated = 0;
						uint32 NumPooled = 0;
						for (const FWebShaderBinding& Gathered : Table)
						{
							const FWebGpuBuffer* Buffer = EnumHasAnyFlags(Gathered.Flags, EWebBindingFlags::Gathered) ? FStageBindings::Get(Bindings.SRVs, Gathered.UEIndex).Buffer : nullptr;
							if (!Buffer)
							{
								continue;
							}

							NumDedicated += Buffer->Chunk ? 0 : 1;
							NumPooled += Buffer->Chunk ? 1 : 0;
						}

						++Stats.GatherFailures;
						LogReplayOnce(FString::Printf(TEXT("WebRHI: %s gathers read-only arrays from more than %u GPU buffers (its gather heaps): %u in dedicated buffers, %u in the read-only pool; skipped"),
							*Shader->Name, Shader->NumGatherHeaps, NumDedicated, NumPooled));
						return false;
					}
					Heaps[NumHeaps++] = Source.Buffer;
				}
				const uint64 Offset = Source.Buffer->BaseOffset + Source.Offset;
				const uint64 Size = FMath::Min<uint64>(Source.Size, Source.Buffer->Size - FMath::Min<uint64>(Source.Offset, Source.Buffer->Size));
				Ranges[Binding.GatherSlot] = FUintVector4(Heap, uint32(Offset / 4), uint32(FMath::DivideAndRoundUp<uint64>(Size, 4)), 0);
				Windows[Heap].Begin = FMath::Min(Windows[Heap].Begin, Offset);
				Windows[Heap].End = FMath::Max(Windows[Heap].End, Offset + Size);
				Stamp(Source.Buffer);
				++Stats.GatheredBindings;
			}

			const uint64 MaxBindingSize = GetDevice().Limits.maxStorageBufferBindingSize;
			const uint64 OffsetAlignment = GetDevice().Limits.minStorageBufferOffsetAlignment;
			for (uint32 Heap = 0; Heap < NumHeaps; ++Heap)
			{
				FHeapWindow& Window = Windows[Heap];
				const uint64 HandleSize = Heaps[Heap]->GetHandleSize();
				if (HandleSize <= MaxBindingSize)
				{
					Window = { .Begin = 0, .End = HandleSize };
					continue;
				}

				Window = { .Begin = AlignDown(Window.Begin, OffsetAlignment), .End = FMath::Min(Align(Window.End, uint64(4)), HandleSize) };
				if (Window.End - Window.Begin > MaxBindingSize)
				{
					++Stats.GatherFailures;
					LogReplayOnce(FString::Printf(TEXT("WebRHI: %s gathers %llu bytes from one GPU buffer, past the device's %llu-byte storage binding limit; skipped"), *Shader->Name, Window.End - Window.Begin, MaxBindingSize));
					return false;
				}
			}

			for (FUintVector4& Range : Ranges)
			{
				if (Range.Z == 0)
				{
					continue;
				}

				Range.Y -= uint32(Windows[Range.X].Begin / 4);
			}
		}

		for (int32 Index = 0; Index < Table.Num(); ++Index)
		{
			const FWebShaderBinding& Binding = Table[Index];
			if (EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::Gathered))
			{
				continue;
			}
			WGPUBindGroupEntry& Entry = Entries.Add_GetRef(WGPU_BIND_GROUP_ENTRY_INIT);
			Entry.binding = Binding.Binding;
			switch (Binding.Kind)
			{
			case EWebBindingKind::UniformBuffer:
			{
				FWebUniformRegion Region;
				const uint32 MinSize = FMath::Max<uint32>(Binding.MinBindingSize, 16);
				if (EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::PackedGlobals))
				{
					Region = Transient.Allocate(Bindings.PackedGlobals.GetData(), FMath::Min<uint32>(Bindings.PackedGlobals.Num(), MinSize), MinSize);
				}
				else if (EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::GatherRanges))
				{
					Ranges.SetNumZeroed(FMath::Max<int32>(Ranges.Num(), MinSize / 16));
					Region = Transient.Allocate(Ranges.GetData(), MinSize, MinSize);
				}
				else
				{
					Region = FStageBindings::Get(Bindings.UniformBuffers, Binding.UEIndex);
					if (!Region.Page)
					{
						MissingBinding(Binding, TEXT("uniform buffer"));
						Region.Page = GetDummyBuffer(EWebBufferKind::Uniform);
					}
					Region.Size = FMath::Max<uint32>(Align(Region.Size, 16u), MinSize);
				}

				if (uint64(Region.Offset) + Region.Size > Region.Page->GetHandleSize())
				{
					LogReplayOnce(FString::Printf(TEXT("WebRHI: %s binds %u bytes at offset %u of a %llu-byte buffer at @group(%u) @binding(%u) (UE index %u); skipped"),
						*Shader->Name, Region.Size, Region.Offset, Region.Page->GetHandleSize(), Binding.Group, Binding.Binding, Binding.UEIndex));
					return false;
				}

				Entry.buffer = Region.Page->Handle;
				Entry.size = Region.Size;
				Stamp(Region.Page);
				if (Shader->DynamicSlots[Index] >= 0)
				{
					Entry.offset = 0;
					Out.DynamicOffsets[Shader->DynamicSlots[Index]] = Region.Offset;
				}
				else
				{
					Entry.offset = Region.Offset;
				}
				break;
			}
			case EWebBindingKind::StorageBuffer:
			{
				if (EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::GatherHeap))
				{
					const uint32 HeapSlot = Binding.GatherSlot < UE::WebShaderCode::MaxGatherHeaps && Heaps[Binding.GatherSlot] ? Binding.GatherSlot : 0;
					const bool bHasHeap = Heaps[HeapSlot] != nullptr;
					FWebGpuBuffer* Heap = bHasHeap ? Heaps[HeapSlot] : GetDummyBuffer(Binding.BufferKind);
					Entry.buffer = Heap->Handle;
					Entry.offset = bHasHeap ? Windows[HeapSlot].Begin : 0;
					Entry.size = bHasHeap ? Windows[HeapSlot].End - Windows[HeapSlot].Begin : Heap->GetHandleSize();
					break;
				}
				FWebBindingSource Source = FStageBindings::Get(Binding.BufferKind == EWebBufferKind::ReadOnlyStorage ? Bindings.SRVs : Bindings.UAVs, Binding.UEIndex);
				if (!Source.Buffer)
				{
					MissingBinding(Binding, TEXT("storage buffer"));
					Source.Buffer = GetDummyBuffer(Binding.BufferKind);
					Source.Offset = 0;
					Source.Size = 256;
				}
				Entry.buffer = Source.Buffer->Handle;
				Entry.offset = Source.Offset;
				Entry.size = Align(FMath::Max<uint32>(Source.Size, 4), 4u);
				if (Entry.offset + Entry.size > Source.Buffer->Size)
				{
					Entry.size = (Source.Buffer->Size - Entry.offset) & ~uint64(3);
				}
				Entry.offset += Source.Buffer->BaseOffset;
				const uint32 StorageOffsetAlignment = GetDevice().Limits.minStorageBufferOffsetAlignment;
				if (!IsAligned(Entry.offset, StorageOffsetAlignment))
				{
					LogReplayOnce(FString::Printf(TEXT("WebRHI: %s binds a storage buffer view whose start is not a multiple of the storage buffer offset alignment (%u) at @group(%u) @binding(%u) (UE index %u); skipped"),
						*Shader->Name, StorageOffsetAlignment, Binding.Group, Binding.Binding, Binding.UEIndex));
					return false;
				}

				Stamp(Source.Buffer);
				break;
			}
			case EWebBindingKind::Sampler:
			{
				FWebGpuSampler* Sampler = FStageBindings::Get(Bindings.Samplers, Binding.UEIndex);
				const EWebSamplerBindingType Type = EWebSamplerBindingType(Overrides[Index]);
				if (!Sampler || !Sampler->Handle)
				{
					MissingBinding(Binding, TEXT("sampler"));
					const int32 DummyIndex = Type == EWebSamplerBindingType::Comparison ? 2 : (Type == EWebSamplerBindingType::NonFiltering ? 1 : 0);
					if (!DummySamplers[DummyIndex])
					{
						WGPUSamplerDescriptor Desc = WGPU_SAMPLER_DESCRIPTOR_INIT;
						Desc.compare = DummyIndex == 2 ? WGPUCompareFunction_Less : WGPUCompareFunction_Undefined;
						DummySamplers[DummyIndex] = wgpuDeviceCreateSampler(GetDevice().Device, &Desc);
					}
					Entry.sampler = DummySamplers[DummyIndex];
				}
				else
				{
					Entry.sampler = Type == EWebSamplerBindingType::NonFiltering && Sampler->bFiltering ? Sampler->NonFiltering : Sampler->Handle;
				}
				break;
			}
			case EWebBindingKind::SampledTexture:
			{
				const FWebBindingSource Source = FStageBindings::Get(Bindings.SRVs, Binding.UEIndex);
				if (Source.TextureView)
				{
					Entry.textureView = Source.TextureView->Resolve();
					Stamp(Source.TextureView->Texture);
				}
				else
				{
					MissingBinding(Binding, TEXT("texture"));
					Entry.textureView = GetDummyTexture(Binding, EWebTextureSampleType(Overrides[Index]));
				}
				break;
			}
			case EWebBindingKind::StorageTexture:
			{
				const FWebBindingSource Source = FStageBindings::Get(Bindings.UAVs, Binding.UEIndex);
				if (!Source.TextureView)
				{
					MissingBinding(Binding, TEXT("storage texture"));
					return false;
				}
				Entry.textureView = Source.TextureView->Resolve();
				Stamp(Source.TextureView->Texture);
				break;
			}
			}
			Key.Add(uint64(Entry.buffer) ^ uint64(Entry.sampler) ^ uint64(Entry.textureView));
			Key.Add(Entry.offset);
			Key.Add(Entry.size);
		}

		const uint64 Hash = CityHash64(reinterpret_cast<const char*>(Key.GetData()), Key.Num() * sizeof(uint64));
		FCachedBindGroup& Cached = BindGroups.FindOrAdd(Hash);
		if (Cached.Group && (Cached.Key.Num() != Key.Num() || FMemory::Memcmp(Cached.Key.GetData(), Key.GetData(), Key.Num() * sizeof(uint64)) != 0))
		{
			wgpuBindGroupRelease(Cached.Group);
			Cached.Group = nullptr;
		}
		if (!Cached.Group)
		{
			WGPUBindGroupDescriptor Desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
			Desc.layout = Layout;
			Desc.entryCount = Entries.Num();
			Desc.entries = Entries.GetData();
			Cached.Group = wgpuDeviceCreateBindGroup(GetDevice().Device, &Desc);
			Cached.Key = TArray<uint64>(Key.GetData(), Key.Num());
		}
		Cached.LastUsedFrame = Frame;
		Out.Group = Cached.Group;
		return true;
	}

	bool FReplay::ApplyGraphics(WGPUIndexFormat StripIndexFormat)
	{
		check(State->GraphicsPipeline);
		FWebGpuShader* VS = State->GraphicsPipeline->VS;
		FWebGpuShader* PS = State->GraphicsPipeline->PS;

		FWebBindingOverrides VSOverrides;
		ComputeOverrides(VS, EWebStage::Vertex, VSOverrides);
		const FWebShaderVariant VSVariant = VS->GetVariant(VSOverrides);
		const uint64 VSHash = FWebGpuShader::HashOverrides(VSOverrides, false, *VS);
		FWebBindingOverrides PSOverrides;
		FWebShaderVariant PSVariant;
		uint64 PSHash = 0;
		if (PS)
		{
			ComputeOverrides(PS, EWebStage::Pixel, PSOverrides);
			PSVariant = PS->GetVariant(PSOverrides);
			PSHash = FWebGpuShader::HashOverrides(PSOverrides, false, *PS);
		}

		WGPURenderPipeline Pipeline = State->GraphicsPipeline->GetPipeline(VSVariant, VSHash, PS ? &PSVariant : nullptr, PSHash, StripIndexFormat == WGPUIndexFormat_Undefined ? WGPUIndexFormat_Uint16 : StripIndexFormat, PassSignature,
			VSOverrides, PSOverrides);
		if (Pipeline != AppliedRenderPipeline)
		{
			wgpuRenderPassEncoderSetPipeline(RenderPass, Pipeline);
			AppliedRenderPipeline = Pipeline;
			bGroupsDirty = true;
		}

		if (bGroupsDirty || State->Stages[uint32(EWebStage::Vertex)].bDirty || State->Stages[uint32(EWebStage::Pixel)].bDirty)
		{
			FBoundGroup Group;
			if (!BuildBindGroup(VS, EWebStage::Vertex, VSVariant.Layout, VSOverrides, Group))
			{
				bGroupsDirty = true;
				return false;
			}
			wgpuRenderPassEncoderSetBindGroup(RenderPass, 0, Group.Group, Group.DynamicOffsets.Num(), Group.DynamicOffsets.GetData());
			if (PS)
			{
				if (!BuildBindGroup(PS, EWebStage::Pixel, PSVariant.Layout, PSOverrides, Group))
				{
					bGroupsDirty = true;
					return false;
				}
				wgpuRenderPassEncoderSetBindGroup(RenderPass, 1, Group.Group, Group.DynamicOffsets.Num(), Group.DynamicOffsets.GetData());
			}
			else
			{
				static WGPUBindGroup EmptyGroup = nullptr;
				if (!EmptyGroup)
				{
					WGPUBindGroupDescriptor Desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
					Desc.layout = GetEmptyBindGroupLayout();
					EmptyGroup = wgpuDeviceCreateBindGroup(GetDevice().Device, &Desc);
				}
				wgpuRenderPassEncoderSetBindGroup(RenderPass, 1, EmptyGroup, 0, nullptr);
			}

			State->Stages[uint32(EWebStage::Vertex)].bDirty = false;
			State->Stages[uint32(EWebStage::Pixel)].bDirty = false;
			bGroupsDirty = false;
		}

		for (int32 Slot = 0; Slot < State->GraphicsPipeline->Buffers.Num(); ++Slot)
		{
			const uint32 StreamIndex = State->GraphicsPipeline->Buffers[Slot].Stream;
			const FVertexStream& Stream = State->VertexStreams[StreamIndex];
			if (DirtyVertexStreams & (1u << StreamIndex))
			{
				if (Stream.Buffer)
				{
					wgpuRenderPassEncoderSetVertexBuffer(RenderPass, Slot, Stream.Buffer->Handle, Stream.Buffer->BaseOffset + Stream.Offset, Stream.Buffer->Size - Stream.Offset);
					DirtyVertexStreams &= ~(1u << StreamIndex);
				}
				else
				{
					LogReplayOnce(FString::Printf(TEXT("WebRHI: %s reads vertex stream %u, which has no buffer"), *State->GraphicsPipeline->Name, StreamIndex));
				}
			}
			Stamp(Stream.Buffer);
		}

		if (bViewportDirty)
		{
			const float MaxX = float(Pass.Width);
			const float MaxY = float(Pass.Height);
			if (State->bViewportSet)
			{
				const float X = FMath::Clamp(State->Viewport.X, 0.0f, MaxX);
				const float Y = FMath::Clamp(State->Viewport.Y, 0.0f, MaxY);
				const float W = FMath::Clamp(State->Viewport.X + State->Viewport.Width, 0.0f, MaxX) - X;
				const float H = FMath::Clamp(State->Viewport.Y + State->Viewport.Height, 0.0f, MaxY) - Y;
				if (X != State->Viewport.X || Y != State->Viewport.Y || W != State->Viewport.Width || H != State->Viewport.Height)
				{
					LogReplayOnce(TEXT("WebRHI: a viewport outside its render target is clamped to it"));
				}

				wgpuRenderPassEncoderSetViewport(RenderPass, X, Y, FMath::Max(W, 0.0f), FMath::Max(H, 0.0f), FMath::Clamp(State->Viewport.MinZ, 0.0f, 1.0f), FMath::Clamp(State->Viewport.MaxZ, 0.0f, 1.0f));
			}

			if (State->Scissor.bEnable)
			{
				const uint32 X = FMath::Min(State->Scissor.MinX, Pass.Width);
				const uint32 Y = FMath::Min(State->Scissor.MinY, Pass.Height);
				const uint32 X1 = FMath::Clamp(State->Scissor.MaxX, X, Pass.Width);
				const uint32 Y1 = FMath::Clamp(State->Scissor.MaxY, Y, Pass.Height);
				wgpuRenderPassEncoderSetScissorRect(RenderPass, X, Y, X1 - X, Y1 - Y);
			}
			else
			{
				wgpuRenderPassEncoderSetScissorRect(RenderPass, 0, 0, Pass.Width, Pass.Height);
			}
			bViewportDirty = false;
		}
		if (bStencilDirty)
		{
			wgpuRenderPassEncoderSetStencilReference(RenderPass, State->StencilRef);
			bStencilDirty = false;
		}
		if (bBlendDirty)
		{
			const WGPUColor Color = { State->BlendFactor.R, State->BlendFactor.G, State->BlendFactor.B, State->BlendFactor.A };
			wgpuRenderPassEncoderSetBlendConstant(RenderPass, &Color);
			bBlendDirty = false;
		}
		return true;
	}

	bool FReplay::ApplyCompute()
	{
		check(State->ComputePipeline);
		FWebGpuShader* CS = State->ComputePipeline->CS;
		FWebBindingOverrides Overrides;
		ComputeOverrides(CS, EWebStage::Compute, Overrides);
		const FWebShaderVariant Variant = CS->GetVariant(Overrides);
		const bool bStorageOnly = false;
		WGPUComputePipeline Pipeline = State->ComputePipeline->GetPipeline(Variant, FWebGpuShader::HashOverrides(Overrides, bStorageOnly, *CS), Overrides);
		if (Pipeline != AppliedComputePipeline)
		{
			wgpuComputePassEncoderSetPipeline(ComputePass, Pipeline);
			AppliedComputePipeline = Pipeline;
		}
		FBoundGroup Group;
		if (!BuildBindGroup(CS, EWebStage::Compute, Variant.Layout, Overrides, Group))
		{
			return false;
		}
		wgpuComputePassEncoderSetBindGroup(ComputePass, 0, Group.Group, Group.DynamicOffsets.Num(), Group.DynamicOffsets.GetData());
		State->Stages[uint32(EWebStage::Compute)].bDirty = false;
		return true;
	}

	void FReplay::UploadBuffer(FWebCmdUploadBuffer& Cmd)
	{
		FWebGpuBuffer* Buffer = Cmd.Buffer;
		const uint32 NumBytes = Align(Cmd.NumBytes, 4u);
		CountUpload(Cmd.Source, Cmd.NumBytes);
		const bool bReferenced = Encoder && Buffer->EncoderStamp == EncoderSerial;
		if (!bReferenced || Cmd.bDiscard)
		{
			if (bReferenced)
			{
				// Commands already encoded keep the old storage; the ones after this write see the new one (CL 60673538)
				RenameGpuBuffer(Buffer);
				Buffer->EncoderStamp = 0;
				++Stats.Renames;
				bGroupsDirty = true;
				DirtyVertexStreams = ~0u;
				AppliedIndexBuffer = nullptr;
			}
			wgpuQueueWriteBuffer(GetDevice().Queue, Buffer->Handle, Buffer->BaseOffset + Cmd.Offset, Cmd.Data, FMath::Min<uint64>(NumBytes, Buffer->Size - Cmd.Offset));
			++Stats.QueueUploads;
		}
		else
		{
			PrepareEncoderCommand(EEncoderCommand::UploadBuffer);
			WGPUBufferDescriptor Desc = WGPU_BUFFER_DESCRIPTOR_INIT;
			Desc.size = NumBytes;
			Desc.usage = WGPUBufferUsage_CopySrc;
			Desc.mappedAtCreation = true;
			WGPUBuffer Staging = wgpuDeviceCreateBuffer(GetDevice().Device, &Desc);
			wgpuBufferWriteMappedRange(Staging, 0, Cmd.Data, NumBytes);
			wgpuBufferUnmap(Staging);
			wgpuCommandEncoderCopyBufferToBuffer(Encoder, Staging, 0, Buffer->Handle, Buffer->BaseOffset + Cmd.Offset, FMath::Min<uint64>(NumBytes, Buffer->Size - Cmd.Offset));
			wgpuBufferRelease(Staging);
		}
		FMemory::Free(Cmd.Data);
	}

	void FReplay::UploadTexture(FWebCmdUploadTexture& Cmd)
	{
		FWebGpuTexture* Texture = Cmd.Texture;
		if (!Texture->CanCopyFromBuffer())
		{
			LogReplayOnce(TEXT("WebRHI: skipped an update of a depth texture other than depth16unorm, which WebGPU cannot copy from a buffer"));
			FMemory::Free(Cmd.Data);
			return;
		}

		const bool bReferenced = Encoder && Texture->EncoderStamp == EncoderSerial;
		const FIntPoint Block = GetBlockSize(Texture->Format);
		const uint32 BlockRows = FMath::DivideAndRoundUp(Cmd.Height, uint32(Block.Y));
		const uint32 RowsPerImage = FMath::Max(Cmd.RowsPerImage, BlockRows);
		const uint32 Slices = FMath::Max(Cmd.Depth, 1u);

		WGPUTexelCopyTextureInfo Destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
		Destination.texture = GetTextureHandle(Texture);
		Destination.mipLevel = Cmd.MipIndex;
		Destination.origin = { Cmd.OriginX, Cmd.OriginY, Cmd.OriginZ };
		Destination.aspect = Texture->bDepth ? WGPUTextureAspect_DepthOnly : WGPUTextureAspect_All;
		const WGPUExtent3D Extent = { AlignArbitrary(Cmd.Width, uint32(Block.X)), AlignArbitrary(Cmd.Height, uint32(Block.Y)), Slices };
		CountUpload(EWebUploadSource::TextureUpdate, uint64(Cmd.BytesPerRow) * BlockRows * Slices);

		if (!bReferenced && !HasPendingPassLoad())
		{
			WGPUTexelCopyBufferLayout Layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
			Layout.bytesPerRow = Cmd.BytesPerRow;
			Layout.rowsPerImage = RowsPerImage;
			const uint64 DataSize = uint64(Cmd.BytesPerRow) * RowsPerImage * (Slices - 1) + uint64(Cmd.BytesPerRow) * BlockRows;
			wgpuQueueWriteTexture(GetDevice().Queue, &Destination, Cmd.Data, DataSize, &Layout, &Extent);
			++Stats.QueueUploads;
		}
		else
		{
			PrepareEncoderCommand(EEncoderCommand::UploadTexture);
			const uint32 AlignedRow = Align(Cmd.BytesPerRow, 256u);
			const uint64 Size = uint64(AlignedRow) * BlockRows * Slices;
			WGPUBufferDescriptor Desc = WGPU_BUFFER_DESCRIPTOR_INIT;
			Desc.size = Align(Size, 4);
			Desc.usage = WGPUBufferUsage_CopySrc;
			Desc.mappedAtCreation = true;
			WGPUBuffer Staging = wgpuDeviceCreateBuffer(GetDevice().Device, &Desc);
			TArray<uint8> Packed;
			Packed.SetNumZeroed(Desc.size);
			for (uint32 Slice = 0; Slice < Slices; ++Slice)
			{
				for (uint32 Row = 0; Row < BlockRows; ++Row)
				{
					FMemory::Memcpy(Packed.GetData() + (uint64(Slice) * BlockRows + Row) * AlignedRow, Cmd.Data + (uint64(Slice) * RowsPerImage + Row) * Cmd.BytesPerRow, Cmd.BytesPerRow);
				}
			}
			wgpuBufferWriteMappedRange(Staging, 0, Packed.GetData(), Packed.Num());
			wgpuBufferUnmap(Staging);
			WGPUTexelCopyBufferInfo Source = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
			Source.buffer = Staging;
			Source.layout.bytesPerRow = AlignedRow;
			Source.layout.rowsPerImage = BlockRows;
			wgpuCommandEncoderCopyBufferToTexture(Encoder, &Source, &Destination, &Extent);
			wgpuBufferRelease(Staging);
			Stamp(Texture);
		}

		FMemory::Free(Cmd.Data);
	}

	void FReplay::ClearUAV(FWebCmdClearUAV& Cmd)
	{
		PrepareEncoderCommand(EEncoderCommand::ClearUAV);
		const FWebBindingSource& Target = Cmd.Target;
		TArray<uint8, TInlineAllocator<16>> Texel;

		if (Target.Buffer)
		{
			if (Target.bStructured)
			{
				const uint32 Word = Cmd.bFloat ? FMath::AsUInt(Cmd.FloatValues.X) : Cmd.UintValues.X;
				Texel.Append(reinterpret_cast<const uint8*>(&Word), 4);
			}
			else if (!EncodeTexel(Target.Format, Cmd.FloatValues, Cmd.UintValues, Cmd.bFloat, Texel))
			{
				LogReplayOnce(FString::Printf(TEXT("WebRHI: ClearUAV of a %s buffer view is not supported"), GPixelFormats[Target.Format].Name));
				return;
			}
			Stamp(Target.Buffer);
			FillBuffer(Target.Buffer, Target.Offset, Target.Size, Texel);
			return;
		}

		FWebGpuTextureView* View = Target.TextureView;
		if (!View)
		{
			return;
		}
		FWebGpuTexture* Texture = View->Texture;
		Stamp(Texture);
		const uint32 Mip = View->Desc.BaseMip;
		const uint32 Width = Texture->GetMipWidth(Mip);
		const uint32 Height = Texture->GetMipHeight(Mip);
		const bool b3D = Texture->Dimension == WGPUTextureDimension_3D;
		const uint32 NumSlices = b3D ? Texture->GetMipDepth(Mip) : View->Desc.NumLayers;
		const uint32 FirstSlice = b3D ? 0 : View->Desc.BaseLayer;
		const FWebFormatInfo& Info = GetFormatInfo(Texture->PixelFormat);

		if (Info.bRenderable && !Texture->bDepth)
		{
			const EWebTextureSampleType SampleType = Info.SampleType;
			WGPUColor Clear;
			if (SampleType == EWebTextureSampleType::Uint || SampleType == EWebTextureSampleType::Sint)
			{
				const FUintVector4 Values = Cmd.bFloat ? FUintVector4(uint32(Cmd.FloatValues.X), uint32(Cmd.FloatValues.Y), uint32(Cmd.FloatValues.Z), uint32(Cmd.FloatValues.W)) : Cmd.UintValues;
				const bool bSigned = SampleType == EWebTextureSampleType::Sint;
				auto ToDouble = [bSigned](uint32 Value) { return bSigned ? double(int32(Value)) : double(Value); };
				Clear = { ToDouble(Values.X), ToDouble(Values.Y), ToDouble(Values.Z), ToDouble(Values.W) };
			}
			else
			{
				const FVector4f Values = Cmd.bFloat ? Cmd.FloatValues : FVector4f(float(Cmd.UintValues.X), float(Cmd.UintValues.Y), float(Cmd.UintValues.Z), float(Cmd.UintValues.W));
				Clear = { Values.X, Values.Y, Values.Z, Values.W };
			}
			for (uint32 Slice = 0; Slice < NumSlices; ++Slice)
			{
				WGPURenderPassColorAttachment Attachment = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
				Attachment.view = Texture->GetRenderTargetView(Mip, FirstSlice + Slice, false);
				if (b3D)
				{
					Attachment.depthSlice = Slice;
				}
				Attachment.loadOp = WGPULoadOp_Clear;
				Attachment.storeOp = WGPUStoreOp_Store;
				Attachment.clearValue = Clear;
				WGPURenderPassDescriptor Desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
				Desc.colorAttachmentCount = 1;
				Desc.colorAttachments = &Attachment;
				WGPURenderPassEncoder ClearPass = wgpuCommandEncoderBeginRenderPass(Encoder, &Desc);
				wgpuRenderPassEncoderEnd(ClearPass);
				wgpuRenderPassEncoderRelease(ClearPass);
			}
			return;
		}

		if (!EncodeTexel(Texture->PixelFormat, Cmd.FloatValues, Cmd.UintValues, Cmd.bFloat, Texel))
		{
			LogReplayOnce(FString::Printf(TEXT("WebRHI: ClearUAV of a %s texture is not supported"), GPixelFormats[Texture->PixelFormat].Name));
			return;
		}
		const uint32 RowBytes = Width * Texel.Num();
		const uint32 BytesPerRow = Align(RowBytes, 256u);
		const uint64 SliceBytes = uint64(BytesPerRow) * Height;
		WGPUBufferDescriptor Desc = WGPU_BUFFER_DESCRIPTOR_INIT;
		Desc.size = SliceBytes;
		Desc.usage = WGPUBufferUsage_CopySrc;
		Desc.mappedAtCreation = true;
		WGPUBuffer Staging = wgpuDeviceCreateBuffer(GetDevice().Device, &Desc);
		TArray<uint8> Row;
		Row.SetNumZeroed(BytesPerRow);
		for (uint32 X = 0; X < Width; ++X)
		{
			FMemory::Memcpy(Row.GetData() + X * Texel.Num(), Texel.GetData(), Texel.Num());
		}

		for (uint64 Offset = 0; Offset < SliceBytes; Offset += BytesPerRow)
		{
			wgpuBufferWriteMappedRange(Staging, Offset, Row.GetData(), BytesPerRow);
		}
		wgpuBufferUnmap(Staging);

		WGPUTexelCopyBufferInfo Source = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
		Source.buffer = Staging;
		Source.layout.bytesPerRow = BytesPerRow;
		Source.layout.rowsPerImage = Height;
		WGPUTexelCopyTextureInfo Destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
		Destination.texture = Texture->Handle;
		Destination.mipLevel = Mip;
		const WGPUExtent3D Extent = { Width, Height, 1 };
		for (uint32 Slice = 0; Slice < NumSlices; ++Slice)
		{
			Destination.origin = { 0, 0, FirstSlice + Slice };
			wgpuCommandEncoderCopyBufferToTexture(Encoder, &Source, &Destination, &Extent);
		}

		wgpuBufferRelease(Staging);
	}

	static FUintPoint GetByteRangeGroups(uint32 Offset, uint32 Size)
	{
		const uint32 NumWords = (Offset + Size + 3) / 4 - Offset / 4;
		const uint32 NumGroups = FMath::DivideAndRoundUp(NumWords, 64u);
		const uint32 GroupsX = FMath::Min(NumGroups, GetDevice().Limits.maxComputeWorkgroupsPerDimension);
		return FUintPoint(GroupsX, FMath::DivideAndRoundUp(NumGroups, GroupsX));
	}

	static WGPUComputePipeline CreateByteRangePipeline(const ANSICHAR* Source, const ANSICHAR* Label)
	{
		WGPUShaderSourceWGSL Wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
		Wgsl.code = { Source, WGPU_STRLEN };
		WGPUShaderModuleDescriptor ModuleDesc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
		ModuleDesc.nextInChain = &Wgsl.chain;
		WGPUShaderModule Module = wgpuDeviceCreateShaderModule(GetDevice().Device, &ModuleDesc);
		WGPUComputePipelineDescriptor Desc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
		Desc.label = { Label, WGPU_STRLEN };
		Desc.compute.module = Module;
		Desc.compute.entryPoint = { "main", WGPU_STRLEN };
		WGPUComputePipeline Pipeline = wgpuDeviceCreateComputePipeline(GetDevice().Device, &Desc);
		wgpuShaderModuleRelease(Module);
		return Pipeline;
	}

	// Writes a repeated pattern of up to 16 bytes over any byte range; WebGPU's own clears and copies need 4-byte alignment
	static const ANSICHAR* GFillShader = R"(
struct Params
{
	offset : u32,
	size : u32,
	patternLength : u32,
	rowStride : u32,
	pattern : vec4<u32>,
}
@group(0) @binding(0) var<storage, read_write> Data : array<u32>;
@group(0) @binding(1) var<uniform> P : Params;
@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) Id : vec3<u32>)
{
	let End = P.offset + P.size;
	let Word = P.offset / 4u + Id.x + Id.y * P.rowStride;
	if (Word * 4u >= End) { return; }
	var Value = Data[Word];
	for (var Byte = 0u; Byte < 4u; Byte++)
	{
		let Address = Word * 4u + Byte;
		if (Address >= P.offset && Address < End)
		{
			let Index = (Address - P.offset) % P.patternLength;
			let Bits = (P.pattern[Index / 4u] >> ((Index % 4u) * 8u)) & 0xFFu;
			Value = (Value & ~(0xFFu << (Byte * 8u))) | (Bits << (Byte * 8u));
		}
	}
	Data[Word] = Value;
}
)";

	void FReplay::FillBuffer(FWebGpuBuffer* Buffer, uint32 Offset, uint32 Size, TConstArrayView<uint8> Pattern)
	{
		check(Pattern.Num() > 0 && Pattern.Num() <= 16);
		Size = uint32(FMath::Min<uint64>(Size, Buffer->Size - Offset));
		if (Size == 0)
		{
			return;
		}
		const bool bZero = !Pattern.ContainsByPredicate([](uint8 Byte) { return Byte != 0; });
		if (bZero && IsAligned(Offset, 4) && IsAligned(Size, 4))
		{
			wgpuCommandEncoderClearBuffer(Encoder, Buffer->Handle, Buffer->BaseOffset + Offset, Size);
			return;
		}
		if (!FillPipeline)
		{
			FillPipeline = CreateByteRangePipeline(GFillShader, "WebRHIFillBuffer");
		}

		const uint32 BindStart = AlignDown(Offset, GetDevice().Limits.minStorageBufferOffsetAlignment);
		const uint32 BindSize = Align(Offset + Size - BindStart, 4u);
		const FUintPoint Groups = GetByteRangeGroups(Offset - BindStart, Size);

		uint32 Params[8] = { Offset - BindStart, Size, uint32(Pattern.Num()), Groups.X * 64, 0, 0, 0, 0 };
		FMemory::Memcpy(&Params[4], Pattern.GetData(), Pattern.Num());
		const FWebUniformRegion Region = Transient.Allocate(Params, sizeof(Params), sizeof(Params));

		WGPUBindGroupEntry Entries[2] = { WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT };
		Entries[0].binding = 0;
		Entries[0].buffer = Buffer->Handle;
		Entries[0].offset = Buffer->BaseOffset + BindStart;
		Entries[0].size = BindSize;
		Entries[1].binding = 1;
		Entries[1].buffer = Region.Page->Handle;
		Entries[1].offset = Region.Offset;
		Entries[1].size = sizeof(Params);
		DispatchByteRange(FillPipeline, Entries, Groups);
	}

	// Copies any byte range; each invocation assembles one destination word from the two source words it straddles
	static const ANSICHAR* GCopyShader = R"(
struct Params
{
	offset : u32,
	size : u32,
	rowStride : u32,
	byteShift : u32,
	wordDelta : i32,
}
@group(0) @binding(0) var<storage, read_write> Dest : array<u32>;
@group(0) @binding(1) var<storage, read> Source : array<u32>;
@group(0) @binding(2) var<uniform> P : Params;
fn LoadSource(Index : i32) -> u32
{
	if (Index < 0 || u32(Index) >= arrayLength(&Source)) { return 0u; }
	return Source[Index];
}
@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) Id : vec3<u32>)
{
	let End = P.offset + P.size;
	let Word = P.offset / 4u + Id.x + Id.y * P.rowStride;
	let First = Word * 4u;
	if (First >= End) { return; }
	let Low = i32(Word) + P.wordDelta;
	var Value = LoadSource(Low);
	if (P.byteShift != 0u)
	{
		Value = (Value >> (P.byteShift * 8u)) | (LoadSource(Low + 1) << (32u - P.byteShift * 8u));
	}
	let Begin = max(First, P.offset);
	let Stop = min(First + 4u, End);
	if (Begin != First || Stop != First + 4u)
	{
		let Mask = (0xFFFFFFFFu << ((Begin - First) * 8u)) & (0xFFFFFFFFu >> ((First + 4u - Stop) * 8u));
		Value = (Dest[Word] & ~Mask) | (Value & Mask);
	}
	Dest[Word] = Value;
}
)";

	void FReplay::CopyBufferUnaligned(const FWebCmdCopyBuffer& Cmd)
	{
		check(Cmd.NumBytes <= MAX_uint32);
		const uint32 Size = uint32(Cmd.NumBytes);
		if (!CopyPipeline)
		{
			CopyPipeline = CreateByteRangePipeline(GCopyShader, "WebRHICopyBuffer");
		}

		WGPUBuffer SourceHandle = Cmd.Source->Handle;
		uint64 SourceStart = Cmd.Source->BaseOffset + Cmd.SourceOffset;
		if (SourceHandle == Cmd.Dest->Handle)
		{
			// One dispatch can't both read and write a buffer, so the source words go through scratch first
			const uint64 AlignedStart = AlignDown(SourceStart, uint64(4));
			const uint64 AlignedSize = Align(SourceStart + Size, uint64(4)) - AlignedStart;
			SourceHandle = GetCopyScratch(AlignedSize);
			wgpuCommandEncoderCopyBufferToBuffer(Encoder, Cmd.Source->Handle, AlignedStart, SourceHandle, 0, AlignedSize);
			SourceStart -= AlignedStart;
		}

		const WGPULimits& Limits = GetDevice().Limits;
		const uint64 OffsetAlignment = Limits.minStorageBufferOffsetAlignment;
		const uint64 SourceBindStart = AlignDown(SourceStart, OffsetAlignment);
		const uint64 SourceBindSize = Align(SourceStart + Size, uint64(4)) - SourceBindStart;
		const uint64 DestStart = Cmd.Dest->BaseOffset + Cmd.DestOffset;
		const uint64 DestBindStart = AlignDown(DestStart, OffsetAlignment);
		const uint64 DestBindSize = Align(DestStart + Size, uint64(4)) - DestBindStart;
		if (FMath::Max(SourceBindSize, DestBindSize) > Limits.maxStorageBufferBindingSize)
		{
			LogReplayOnce(FString::Printf(TEXT("WebRHI: an unaligned buffer copy binds more than the device's %llu-byte storage binding limit; skipped"), Limits.maxStorageBufferBindingSize));
			return;
		}

		const uint32 SourceOffset = uint32(SourceStart - SourceBindStart);
		const uint32 DestOffset = uint32(DestStart - DestBindStart);
		const int32 ByteDelta = int32(SourceOffset) - int32(DestOffset);
		const FUintPoint Groups = GetByteRangeGroups(DestOffset, Size);

		const uint32 Params[8] = { DestOffset, Size, Groups.X * 64, uint32(ByteDelta & 3), uint32(ByteDelta >> 2), 0, 0, 0 };
		const FWebUniformRegion Region = Transient.Allocate(Params, sizeof(Params), sizeof(Params));

		WGPUBindGroupEntry Entries[3] = { WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT };
		Entries[0].binding = 0;
		Entries[0].buffer = Cmd.Dest->Handle;
		Entries[0].offset = DestBindStart;
		Entries[0].size = DestBindSize;
		Entries[1].binding = 1;
		Entries[1].buffer = SourceHandle;
		Entries[1].offset = SourceBindStart;
		Entries[1].size = SourceBindSize;
		Entries[2].binding = 2;
		Entries[2].buffer = Region.Page->Handle;
		Entries[2].offset = Region.Offset;
		Entries[2].size = sizeof(Params);
		DispatchByteRange(CopyPipeline, Entries, Groups);
	}

	void FReplay::DispatchByteRange(WGPUComputePipeline Pipeline, TConstArrayView<WGPUBindGroupEntry> Entries, FUintPoint Groups)
	{
		WGPUBindGroupLayout Layout = wgpuComputePipelineGetBindGroupLayout(Pipeline, 0);
		WGPUBindGroupDescriptor GroupDesc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
		GroupDesc.layout = Layout;
		GroupDesc.entryCount = Entries.Num();
		GroupDesc.entries = Entries.GetData();
		WGPUBindGroup Group = wgpuDeviceCreateBindGroup(GetDevice().Device, &GroupDesc);
		wgpuBindGroupLayoutRelease(Layout);

		WGPUComputePassEncoder DispatchPass = wgpuCommandEncoderBeginComputePass(Encoder, nullptr);
		wgpuComputePassEncoderSetPipeline(DispatchPass, Pipeline);
		wgpuComputePassEncoderSetBindGroup(DispatchPass, 0, Group, 0, nullptr);
		wgpuComputePassEncoderDispatchWorkgroups(DispatchPass, Groups.X, Groups.Y, 1);
		wgpuComputePassEncoderEnd(DispatchPass);
		wgpuComputePassEncoderRelease(DispatchPass);
		wgpuBindGroupRelease(Group);
	}

	void FReplay::CopyTexture(FWebCmdCopyTexture& Cmd)
	{
		PrepareEncoderCommand(EEncoderCommand::CopyTexture);
		FWebGpuTexture* Source = Cmd.Source;
		FWebGpuTexture* Dest = Cmd.Dest;
		const FRHICopyTextureInfo& Info = Cmd.Info;
		Stamp(Source);
		Stamp(Dest);

		const FIntPoint Block = GetBlockSize(Source->Format);
		const FIntPoint DestBlock = GetBlockSize(Dest->Format);
		const uint32 BytesPerBlock = GetBytesPerBlock(Source->Format);
		// WebGPU copies a texture only within its format, so blocks a shader wrote into an uncompressed texture go through a buffer
		const bool bBlocksIntoCompressed = Block == FIntPoint(1, 1) && DestBlock != FIntPoint(1, 1) && BytesPerBlock == GetBytesPerBlock(Dest->Format);
		const bool bIsSameFormat = Source->Format == Dest->Format;

		for (uint32 MipOffset = 0; MipOffset < FMath::Max(Info.NumMips, 1u); ++MipOffset)
		{
			const uint32 SourceMip = Info.SourceMipIndex + MipOffset;
			const uint32 DestMip = Info.DestMipIndex + MipOffset;
			const FIntVector SourcePosition(Info.SourcePosition.X >> MipOffset, Info.SourcePosition.Y >> MipOffset, Info.SourcePosition.Z >> MipOffset);
			const FIntVector DestPosition(Info.DestPosition.X >> MipOffset, Info.DestPosition.Y >> MipOffset, Info.DestPosition.Z >> MipOffset);
			const uint32 SourceMipWidth = Source->GetMipWidth(SourceMip);
			const uint32 SourceMipHeight = Source->GetMipHeight(SourceMip);
			FIntVector Size = Info.Size;
			if (Size == FIntVector::ZeroValue)
			{
				Size = FIntVector(SourceMipWidth, SourceMipHeight, Source->GetMipDepth(SourceMip));
			}
			else if (MipOffset > 0)
			{
				const FIntVector End = Info.SourcePosition + Size;
				Size = FIntVector(FMath::Max(End.X >> MipOffset, 1) - SourcePosition.X, FMath::Max(End.Y >> MipOffset, 1) - SourcePosition.Y, FMath::Max(End.Z >> MipOffset, 1) - SourcePosition.Z);
				if (Size.X <= 0 || Size.Y <= 0 || Size.Z <= 0)
				{
					continue;
				}
			}

			const bool bSource3D = Source->Dimension == WGPUTextureDimension_3D;
			const uint32 Layers = bSource3D ? uint32(FMath::Max(Size.Z, 1)) : FMath::Max(Info.NumSlices, 1u);

			WGPUTexelCopyTextureInfo From = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
			From.texture = GetTextureHandle(Source);
			From.mipLevel = SourceMip;
			From.origin = { uint32(SourcePosition.X), uint32(SourcePosition.Y), bSource3D ? uint32(SourcePosition.Z) : Info.SourceSliceIndex };
			From.aspect = WGPUTextureAspect_All;
			const WGPUExtent3D Extent = { AlignArbitrary(uint32(Size.X), uint32(Block.X)), AlignArbitrary(uint32(Size.Y), uint32(Block.Y)), Layers };

			if (Dest->Staging)
			{
				if (SkipDepth24PlusBufferCopy(Source->Format))
				{
					continue;
				}

				WGPUTexelCopyBufferInfo To = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
				To.buffer = Dest->Staging;
				To.layout.bytesPerRow = Dest->StagingBytesPerRow;
				To.layout.rowsPerImage = FMath::DivideAndRoundUp<uint32>(Dest->Height, GetBlockSize(Dest->Format).Y);
				const uint64 DestRowOffset = uint64(DestPosition.Y / DestBlock.Y) * To.layout.bytesPerRow + uint64(DestPosition.X / DestBlock.X) * GetBytesPerBlock(Dest->Format);
				const uint32 DestImage = Dest->Dimension == WGPUTextureDimension_3D ? uint32(DestPosition.Z) : Info.DestSliceIndex;
				To.layout.offset = uint64(DestImage) * To.layout.bytesPerRow * To.layout.rowsPerImage + DestRowOffset;
				From.aspect = Source->bDepth ? WGPUTextureAspect_DepthOnly : WGPUTextureAspect_All;
				const uint32 DestStagingImages = FMath::Max(Dest->Depth, Dest->NumLayers);
				const WGPUExtent3D Clamped = { FMath::Min<uint32>(Extent.width, Dest->Width - DestPosition.X), FMath::Min<uint32>(Extent.height, Dest->Height - DestPosition.Y), FMath::Min<uint32>(Extent.depthOrArrayLayers, DestStagingImages - DestImage) };
				const bool bCoversSourceSubresource = SourcePosition.X == 0 && SourcePosition.Y == 0 && Clamped.width == SourceMipWidth && Clamped.height == SourceMipHeight;
				if (!Source->bDepth || bCoversSourceSubresource)
				{
					wgpuCommandEncoderCopyTextureToBuffer(Encoder, &From, &To, &Clamped);
					continue;
				}

				const uint32 TexelBytes = GetBytesPerBlock(Source->Format);
				const uint64 SourceRowOffset = uint64(SourcePosition.X) * TexelBytes;
				const uint64 RowBytes = uint64(Clamped.width) * TexelBytes;
				if (((SourceRowOffset | To.layout.offset | RowBytes) & 3) != 0)
				{
					LogReplayOnce(TEXT("WebRHI: skipped a depth readback of a sub-rectangle whose rows are not 4-byte aligned"));
					continue;
				}

				WGPUTexelCopyBufferInfo Whole = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
				Whole.layout.bytesPerRow = Align(SourceMipWidth * TexelBytes, 256u);
				Whole.layout.rowsPerImage = SourceMipHeight;
				Whole.buffer = GetCopyScratch(uint64(Whole.layout.bytesPerRow) * SourceMipHeight * Clamped.depthOrArrayLayers);
				From.origin.x = 0;
				From.origin.y = 0;
				const WGPUExtent3D WholeExtent = { SourceMipWidth, SourceMipHeight, Clamped.depthOrArrayLayers };
				wgpuCommandEncoderCopyTextureToBuffer(Encoder, &From, &Whole, &WholeExtent);
				for (uint32 Layer = 0; Layer < Clamped.depthOrArrayLayers; ++Layer)
				{
					for (uint32 Row = 0; Row < Clamped.height; ++Row)
					{
						const uint64 ScratchOffset = (uint64(Layer) * SourceMipHeight + uint64(SourcePosition.Y) + Row) * Whole.layout.bytesPerRow + SourceRowOffset;
						const uint64 StagingOffset = To.layout.offset + (uint64(Layer) * To.layout.rowsPerImage + Row) * To.layout.bytesPerRow;
						wgpuCommandEncoderCopyBufferToBuffer(Encoder, Whole.buffer, ScratchOffset, To.buffer, StagingOffset, RowBytes);
					}
				}

				continue;
			}

			WGPUTexelCopyTextureInfo To = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
			To.texture = GetTextureHandle(Dest);
			To.mipLevel = DestMip;
			To.origin = { uint32(DestPosition.X), uint32(DestPosition.Y), Dest->Dimension == WGPUTextureDimension_3D ? uint32(DestPosition.Z) : Info.DestSliceIndex };

			if (!bBlocksIntoCompressed)
			{
				if (!bIsSameFormat)
				{
					LogReplayOnce(FString::Printf(TEXT("WebRHI: skipped a texture copy from %s to %s; WebGPU copies textures only within one format"), GPixelFormats[Source->PixelFormat].Name, GPixelFormats[Dest->PixelFormat].Name));
					continue;
				}

				const bool bMustCopyWholeSubresource = Source->bDepth || Source->NumSamples > 1;
				const bool bCoversSubresources = SourcePosition.X == 0 && SourcePosition.Y == 0 && DestPosition.X == 0 && DestPosition.Y == 0
					&& Extent.width == SourceMipWidth && Extent.height == SourceMipHeight && Extent.width == Dest->GetMipWidth(DestMip) && Extent.height == Dest->GetMipHeight(DestMip);
				if (bMustCopyWholeSubresource && !bCoversSubresources)
				{
					LogReplayOnce(TEXT("WebRHI: skipped a partial copy of a depth or multisampled texture; WebGPU copies those only as whole subresources"));
					continue;
				}

				wgpuCommandEncoderCopyTextureToTexture(Encoder, &From, &To, &Extent);
				continue;
			}

			const uint32 BytesPerRow = Align(Extent.width * BytesPerBlock, 256u);
			WGPUTexelCopyBufferInfo Through = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
			Through.buffer = GetCopyScratch(uint64(BytesPerRow) * Extent.height * Extent.depthOrArrayLayers);
			Through.layout.bytesPerRow = BytesPerRow;
			Through.layout.rowsPerImage = Extent.height;
			wgpuCommandEncoderCopyTextureToBuffer(Encoder, &From, &Through, &Extent);

			const WGPUExtent3D DestExtent = { Extent.width * uint32(DestBlock.X), Extent.height * uint32(DestBlock.Y), Extent.depthOrArrayLayers };
			wgpuCommandEncoderCopyBufferToTexture(Encoder, &Through, &To, &DestExtent);
		}
	}

	void FReplay::BeginQuery(FWebGpuQuery* Query, uint64 Generation)
	{
		if (Query->Type != RQT_Occlusion)
		{
			return;
		}
		EnsureRenderSegment();
		if (!bSegmentHasQueries || EncoderQueries.Num() >= int32(MaxOcclusionQueries))
		{
			LogReplayOnce(TEXT("WebRHI: an occlusion query in a render pass that declared none (or over the per-encoder limit) reads as visible"));
			Query->SetResult(Generation, 1);
			return;
		}

		ActiveQuery = EncoderQueries.Add({ Query, Generation });
		wgpuRenderPassEncoderBeginOcclusionQuery(RenderPass, uint32(ActiveQuery));
	}

	void FReplay::EndQuery(FWebGpuQuery* Query)
	{
		if (Query->Type == RQT_Occlusion)
		{
			if (ActiveQuery != INDEX_NONE && EncoderQueries[ActiveQuery].Query == Query)
			{
				wgpuRenderPassEncoderEndOcclusionQuery(RenderPass);
				ActiveQuery = INDEX_NONE;
			}
			return;
		}
		LogReplayOnce(TEXT("WebRHI: timestamp queries are not supported (GSupportsTimestampRenderQueries is false); the query reads 0"));
		Query->SetResult(Query->Generation.load(), 0);
	}

	void FReplay::EndActiveQuery()
	{
		if (ActiveQuery != INDEX_NONE)
		{
			wgpuRenderPassEncoderEndOcclusionQuery(RenderPass);
			EncoderQueries[ActiveQuery].bForceVisible = true;
			ActiveQuery = INDEX_NONE;
		}
	}

	struct FQueryReadback
	{
		WGPUBuffer Resolve = nullptr;
		WGPUBuffer Readback = nullptr;
		TArray<FWebEncoderQuery> Queries;
	};

	void FReplay::ResolveQueries()
	{
		if (EncoderQueries.IsEmpty())
		{
			return;
		}
		const uint64 Size = uint64(EncoderQueries.Num()) * sizeof(uint64);
		FQueryReadback* Readback = new FQueryReadback();
		WGPUBufferDescriptor Desc = WGPU_BUFFER_DESCRIPTOR_INIT;
		Desc.size = Size;
		Desc.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc;
		Readback->Resolve = wgpuDeviceCreateBuffer(GetDevice().Device, &Desc);
		Desc.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
		Readback->Readback = wgpuDeviceCreateBuffer(GetDevice().Device, &Desc);
		wgpuCommandEncoderResolveQuerySet(Encoder, OcclusionSet, 0, EncoderQueries.Num(), Readback->Resolve, 0);
		wgpuCommandEncoderCopyBufferToBuffer(Encoder, Readback->Resolve, 0, Readback->Readback, 0, Size);
		Readback->Queries = MoveTemp(EncoderQueries);
		EncoderQueries.Reset();

		GetQueue().OnCompleted(EncoderSerial, [Readback, Size]()
		{
			GetExecutor().BeginPendingCallback();
			WGPUBufferMapCallbackInfo Callback = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
			Callback.mode = ExecutorCallbackMode;
			Callback.userdata1 = Readback;
			Callback.callback = [](WGPUMapAsyncStatus Status, WGPUStringView Message, void* UserData1, void* UserData2)
			{
				GetExecutor().EndPendingCallback();
				FQueryReadback* Readback = static_cast<FQueryReadback*>(UserData1);
				TArray<uint64> Results;
				Results.SetNumZeroed(Readback->Queries.Num());
				const bool bIsMapped = Status == WGPUMapAsyncStatus_Success;
				if (bIsMapped)
				{
					wgpuBufferReadMappedRange(Readback->Readback, 0, Results.GetData(), Results.Num() * sizeof(uint64));
					wgpuBufferUnmap(Readback->Readback);
				}

				for (int32 Index = 0; Index < Readback->Queries.Num(); ++Index)
				{
					const FWebEncoderQuery& Use = Readback->Queries[Index];
					FWebGpuQuery* Query = Use.Query;
					const bool bReadsAsVisible = Use.bForceVisible || !bIsMapped;
					const uint64 Result = bReadsAsVisible ? FMath::Max<uint64>(Results[Index], 1) : Results[Index];
					if (!Query->bReleased && Query->SetResult(Use.Generation, Result))
					{
						TArray<TUniqueFunction<void()>> Waiters = MoveTemp(Query->Waiters);
						for (TUniqueFunction<void()>& Waiter : Waiters)
						{
							Waiter();
						}
					}

					if (--Query->PendingReadbacks == 0 && Query->bReleased)
					{
						delete Query;
					}
				}
				wgpuBufferRelease(Readback->Resolve);
				wgpuBufferRelease(Readback->Readback);
				delete Readback;
			};
			wgpuBufferMapAsync(Readback->Readback, WGPUMapMode_Read, 0, Size, Callback);
		});
		for (const FWebEncoderQuery& Use : Readback->Queries)
		{
			++Use.Query->PendingReadbacks;
			if (Use.Generation > Use.Query->SubmittedGeneration.load())
			{
				Use.Query->SubmittedGeneration.store(Use.Generation);
			}
		}
	}

	WGPUBuffer FReplay::GetCopyScratch(uint64 Size)
	{
		if (CopyScratchSize < Size)
		{
			if (CopyScratch)
			{
				wgpuBufferRelease(CopyScratch);
			}

			WGPUBufferDescriptor Desc = WGPU_BUFFER_DESCRIPTOR_INIT;
			Desc.size = FMath::RoundUpToPowerOfTwo64(Size);
			Desc.usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst | WGPUBufferUsage_Storage;
			CopyScratch = wgpuDeviceCreateBuffer(GetDevice().Device, &Desc);
			CopyScratchSize = Desc.size;
		}

		return CopyScratch;
	}

	void FReplay::Submit()
	{
		if (!Encoder)
		{
			return;
		}
		EndComputePass();
		if (RenderPass)
		{
			EndActiveQuery();
			wgpuRenderPassEncoderEnd(RenderPass);
			wgpuRenderPassEncoderRelease(RenderPass);
			RenderPass = nullptr;
			bSegmentOpen = false;
		}
		ResolveQueries();
		Transient.Flush(EncoderSerial);
		WGPUCommandBuffer CommandBuffer = wgpuCommandEncoderFinish(Encoder, nullptr);
		wgpuCommandEncoderRelease(Encoder);
		Encoder = nullptr;
		const uint64 Serial = GetQueue().Submit(CommandBuffer);
		check(Serial == EncoderSerial);
		wgpuCommandBufferRelease(CommandBuffer);
		if (StagingCopies.IsEmpty())
		{
			return;
		}

		for (const FStagingCopy& Copy : StagingCopies)
		{
			++Copy.Shadow->NumPendingReads;
		}

		GetQueue().OnCompleted(Serial, [Copies = MoveTemp(StagingCopies)]() mutable
		{
			for (FStagingCopy& Copy : Copies)
			{
				ReadStagingAsync(Copy.Shadow, MoveTemp(Copy.Read));
			}
		});
		StagingCopies.Reset();
	}

	void FReplay::Execute(FWebCommandStream& Stream, bool bImmediateContext)
	{
		BeginStream(bImmediateContext);
		TArray<uint8, TAlignedHeapAllocator<16>>& Data = Stream.GetData();
		uint8* Cursor = Data.GetData();
		uint8* const End = Cursor + Data.Num();
		while (Cursor < End)
		{
			FWebCommandHeader* Header = reinterpret_cast<FWebCommandHeader*>(Cursor);
			Cursor += Header->Size;
			switch (Header->Type)
			{
			case EWebCommand::BeginRenderPass:
			{
				EnsureEncoder();
				EndComputePass();
				Pass = *static_cast<FWebCmdBeginRenderPass*>(Header);
				PassSignature = FWebPassSignature();
				PassSignature.NumColors = Pass.NumColors;
				for (uint32 Index = 0; Index < Pass.NumColors; ++Index)
				{
					const FWebColorAttachment& Color = Pass.Colors[Index];
					PassSignature.Colors[Index] = Color.Texture->Viewport ? Color.Texture->Viewport->Format
						: (Color.bSrgb && Color.Texture->SrgbFormat != WGPUTextureFormat_Undefined ? Color.Texture->SrgbFormat : Color.Texture->Format);
					PassSignature.NumSamples = Color.Texture->NumSamples;
				}
				if (Pass.Depth)
				{
					PassSignature.Depth = Pass.Depth->Format;
					PassSignature.NumSamples = Pass.Depth->NumSamples;
				}
				bInRHIPass = true;
				bResume = false;
				bMaySplit = ScanForSplits(Cursor, End);
				State->bViewportSet = false;
				bViewportDirty = true;
				State->Scissor.bEnable = false;
				break;
			}
			case EWebCommand::EndRenderPass:
				if (HasPendingPassLoad())
				{
					BeginRenderSegment();
				}

				EndRenderSegment();
				bInRHIPass = false;
				bResume = false;
				break;
			case EWebCommand::SetGraphicsPipeline:
				State->GraphicsPipeline = static_cast<FWebCmdSetGraphicsPipeline*>(Header)->Pipeline;
				bGroupsDirty = true;
				DirtyVertexStreams = ~0u;
				break;
			case EWebCommand::SetComputePipeline:
				State->ComputePipeline = static_cast<FWebCmdSetComputePipeline*>(Header)->Pipeline;
				State->Stages[uint32(EWebStage::Compute)].bDirty = true;
				break;
			case EWebCommand::SetViewport:
				State->Viewport = *static_cast<FWebCmdSetViewport*>(Header);
				State->bViewportSet = true;
				bViewportDirty = true;
				break;
			case EWebCommand::SetScissor:
				State->Scissor = *static_cast<FWebCmdSetScissor*>(Header);
				bViewportDirty = true;
				break;
			case EWebCommand::SetStencilRef:
				State->StencilRef = static_cast<FWebCmdSetStencilRef*>(Header)->StencilRef;
				bStencilDirty = true;
				break;
			case EWebCommand::SetBlendFactor:
				State->BlendFactor = static_cast<FWebCmdSetBlendFactor*>(Header)->Factor;
				bBlendDirty = true;
				break;
			case EWebCommand::SetVertexBuffer:
			{
				const FWebCmdSetVertexBuffer& Cmd = *static_cast<FWebCmdSetVertexBuffer*>(Header);
				State->VertexStreams[Cmd.Slot] = { Cmd.Buffer, Cmd.Offset };
				DirtyVertexStreams |= 1u << Cmd.Slot;
				break;
			}
			case EWebCommand::SetUniformBuffer:
			{
				const FWebCmdSetUniformBuffer& Cmd = *static_cast<FWebCmdSetUniformBuffer*>(Header);
				FStageBindings& Stage = State->Stages[uint32(Cmd.Stage)];
				FStageBindings::At(Stage.UniformBuffers, Cmd.Slot) = Cmd.Region;
				Stage.bDirty = true;
				break;
			}
			case EWebCommand::SetResource:
			{
				const FWebCmdSetResource& Cmd = *static_cast<FWebCmdSetResource*>(Header);
				FStageBindings& Stage = State->Stages[uint32(Cmd.Stage)];
				FStageBindings::At(Cmd.SlotType == EWebResourceSlot::SRV ? Stage.SRVs : Stage.UAVs, Cmd.Index) = Cmd.Source;
				Stage.bDirty = true;
				break;
			}
			case EWebCommand::SetSampler:
			{
				const FWebCmdSetSampler& Cmd = *static_cast<FWebCmdSetSampler*>(Header);
				FStageBindings& Stage = State->Stages[uint32(Cmd.Stage)];
				FStageBindings::At(Stage.Samplers, Cmd.Index) = Cmd.Sampler;
				Stage.bDirty = true;
				break;
			}
			case EWebCommand::SetPackedGlobals:
			{
				FWebCmdSetPackedGlobals& Cmd = *static_cast<FWebCmdSetPackedGlobals*>(Header);
				FStageBindings& Stage = State->Stages[uint32(Cmd.Stage)];
				Stage.PackedGlobals = TArray<uint8>(FWebCommandStream::GetPayload(Cmd), Cmd.NumBytes);
				Stage.bDirty = true;
				break;
			}
			case EWebCommand::Draw:
			{
				const FWebCmdDraw& Cmd = *static_cast<FWebCmdDraw*>(Header);
				EnsureRenderSegment();
				if (!ApplyGraphics(WGPUIndexFormat_Undefined))
				{
					++Stats.SkippedDraws;
					break;
				}
				++Stats.Draws;
				wgpuRenderPassEncoderDraw(RenderPass, Cmd.VertexCount, Cmd.InstanceCount, Cmd.FirstVertex, Cmd.FirstInstance);
				break;
			}
			case EWebCommand::DrawIndexed:
			{
				const FWebCmdDrawIndexed& Cmd = *static_cast<FWebCmdDrawIndexed*>(Header);
				EnsureRenderSegment();
				if (!ApplyGraphics(Cmd.IndexFormat))
				{
					++Stats.SkippedDraws;
					break;
				}
				++Stats.Draws;
				if (Cmd.IndexBuffer->Handle != AppliedIndexBuffer || Cmd.IndexFormat != AppliedIndexFormat)
				{
					wgpuRenderPassEncoderSetIndexBuffer(RenderPass, Cmd.IndexBuffer->Handle, Cmd.IndexFormat, 0, Cmd.IndexBuffer->Size);
					AppliedIndexBuffer = Cmd.IndexBuffer->Handle;
					AppliedIndexFormat = Cmd.IndexFormat;
				}
				Stamp(Cmd.IndexBuffer);
				wgpuRenderPassEncoderDrawIndexed(RenderPass, Cmd.IndexCount, Cmd.InstanceCount, Cmd.FirstIndex, Cmd.BaseVertex, Cmd.FirstInstance);
				break;
			}
			case EWebCommand::DrawIndirect:
			{
				const FWebCmdDrawIndirect& Cmd = *static_cast<FWebCmdDrawIndirect*>(Header);
				EnsureRenderSegment();
				if (!ApplyGraphics(Cmd.IndexFormat))
				{
					++Stats.SkippedDraws;
					break;
				}
				++Stats.Draws;
				Stamp(Cmd.ArgumentBuffer);
				if (Cmd.IndexBuffer)
				{
					if (Cmd.IndexBuffer->Handle != AppliedIndexBuffer || Cmd.IndexFormat != AppliedIndexFormat)
					{
						wgpuRenderPassEncoderSetIndexBuffer(RenderPass, Cmd.IndexBuffer->Handle, Cmd.IndexFormat, 0, Cmd.IndexBuffer->Size);
						AppliedIndexBuffer = Cmd.IndexBuffer->Handle;
						AppliedIndexFormat = Cmd.IndexFormat;
					}
					Stamp(Cmd.IndexBuffer);
					wgpuRenderPassEncoderDrawIndexedIndirect(RenderPass, Cmd.ArgumentBuffer->Handle, Cmd.ArgumentOffset);
				}
				else
				{
					wgpuRenderPassEncoderDrawIndirect(RenderPass, Cmd.ArgumentBuffer->Handle, Cmd.ArgumentOffset);
				}
				break;
			}
			case EWebCommand::Dispatch:
			{
				const FWebCmdDispatch& Cmd = *static_cast<FWebCmdDispatch*>(Header);
				EnsureComputePass();
				if (!ApplyCompute())
				{
					++Stats.SkippedDraws;
					break;
				}
				++Stats.Dispatches;
				wgpuComputePassEncoderDispatchWorkgroups(ComputePass, Cmd.X, Cmd.Y, Cmd.Z);
				break;
			}
			case EWebCommand::DispatchIndirect:
			{
				const FWebCmdDispatchIndirect& Cmd = *static_cast<FWebCmdDispatchIndirect*>(Header);
				EnsureComputePass();
				if (!ApplyCompute())
				{
					++Stats.SkippedDraws;
					break;
				}
				++Stats.Dispatches;
				Stamp(Cmd.ArgumentBuffer);
				wgpuComputePassEncoderDispatchWorkgroupsIndirect(ComputePass, Cmd.ArgumentBuffer->Handle, Cmd.ArgumentOffset);
				break;
			}
			case EWebCommand::CopyBuffer:
			{
				const FWebCmdCopyBuffer& Cmd = *static_cast<FWebCmdCopyBuffer*>(Header);
				PrepareEncoderCommand(EEncoderCommand::CopyBuffer);
				Stamp(Cmd.Source);
				Stamp(Cmd.Dest);
				const uint64 Size = Cmd.NumBytes;
				if (Size == 0)
				{
					break;
				}

				if (!IsAligned(Cmd.SourceOffset | Cmd.DestOffset | Size, 4))
				{
					CopyBufferUnaligned(Cmd);
				}
				else if (Cmd.Source->Handle == Cmd.Dest->Handle)
				{
					// Pooled buffers can share a handle, and WebGPU rejects a copy within one buffer
					WGPUBuffer Scratch = GetCopyScratch(Size);
					wgpuCommandEncoderCopyBufferToBuffer(Encoder, Cmd.Source->Handle, Cmd.Source->BaseOffset + Cmd.SourceOffset, Scratch, 0, Size);
					wgpuCommandEncoderCopyBufferToBuffer(Encoder, Scratch, 0, Cmd.Dest->Handle, Cmd.Dest->BaseOffset + Cmd.DestOffset, Size);
				}
				else
				{
					wgpuCommandEncoderCopyBufferToBuffer(Encoder, Cmd.Source->Handle, Cmd.Source->BaseOffset + Cmd.SourceOffset, Cmd.Dest->Handle, Cmd.Dest->BaseOffset + Cmd.DestOffset, Size);
				}
				break;
			}
			case EWebCommand::CopyTexture:
				CopyTexture(*static_cast<FWebCmdCopyTexture*>(Header));
				break;
			case EWebCommand::CopyToStaging:
			{
				const FWebCmdCopyToStaging& Cmd = *static_cast<FWebCmdCopyToStaging*>(Header);
				PrepareEncoderCommand(EEncoderCommand::CopyToStaging);
				Stamp(Cmd.Source);
				const uint64 CopyBytes = Align(Cmd.Lead + Cmd.NumBytes, 4u);
				if (!Cmd.Staging->Shadow)
				{
					wgpuCommandEncoderCopyBufferToBuffer(Encoder, Cmd.Source->Handle, Cmd.Source->BaseOffset + Cmd.Offset, Cmd.Staging->Handle, 0, CopyBytes);
					break;
				}

				// One read per staging buffer per submission: a second map of the same buffer would fail
				FStagingCopy* Copy = StagingCopies.FindByPredicate([&Cmd](const FStagingCopy& Pending) { return Pending.Shadow == Cmd.Staging->Shadow; });
				if (!Copy)
				{
					// A submission cannot write a buffer whose map is pending, so a copy made while an earlier read is in flight gets a buffer of its own
					WGPUBuffer ReadBuffer = Cmd.Staging->Handle;
					if (Cmd.Staging->Shadow->NumPendingReads > 0)
					{
						WGPUBufferDescriptor Desc = WGPU_BUFFER_DESCRIPTOR_INIT;
						Desc.size = Cmd.Staging->Size;
						Desc.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
						ReadBuffer = wgpuDeviceCreateBuffer(GetDevice().Device, &Desc);
					}
					else
					{
						wgpuBufferAddRef(ReadBuffer);
					}

					Copy = &StagingCopies.Add_GetRef({ .Shadow = Cmd.Staging->Shadow, .Read = { .Buffer = ReadBuffer, .Generation = Cmd.Generation, .Lead = Cmd.Lead, .NumBytes = Cmd.NumBytes } });
				}

				wgpuCommandEncoderCopyBufferToBuffer(Encoder, Cmd.Source->Handle, Cmd.Source->BaseOffset + Cmd.Offset, Copy->Read.Buffer, 0, CopyBytes);
				Copy->Read.NumBytes = FMath::Max(Copy->Read.NumBytes, Cmd.NumBytes);
				Copy->Read.Lead = Cmd.Lead;
				Copy->Read.Generation = Cmd.Generation;
				break;
			}
			case EWebCommand::UploadBuffer:
				UploadBuffer(*static_cast<FWebCmdUploadBuffer*>(Header));
				break;
			case EWebCommand::UploadTexture:
				UploadTexture(*static_cast<FWebCmdUploadTexture*>(Header));
				break;
			case EWebCommand::ClearUAV:
				ClearUAV(*static_cast<FWebCmdClearUAV*>(Header));
				break;
			case EWebCommand::WriteFence:
				EnsureEncoder();
			{
				const FWebCmdWriteFence& Cmd = *static_cast<FWebCmdWriteFence*>(Header);
				WriteFence(Cmd.Fence, Cmd.Generation);
				break;
			}
			case EWebCommand::BeginQuery:
			{
				const FWebCmdQuery& Cmd = *static_cast<FWebCmdQuery*>(Header);
				BeginQuery(Cmd.Query, Cmd.Generation);
				break;
			}
			case EWebCommand::EndQuery:
				EndQuery(static_cast<FWebCmdEndQuery*>(Header)->Query);
				break;
			case EWebCommand::RetireUniform:
				EnsureEncoder();
				RetireUniform(static_cast<FWebCmdRetireUniform*>(Header)->Region);
				break;
			case EWebCommand::DeleteBuffer:
				delete static_cast<FWebCmdDeleteBuffer*>(Header)->Buffer;
				break;
			case EWebCommand::Present:
			{
				const FWebCmdPresent& PresentCommand = *static_cast<FWebCmdPresent*>(Header);
				FWebGpuViewport* PresentViewport = PresentCommand.Viewport;
				EnsureEncoder();
				EndComputePass();
				EndRenderSegment();
				WGPUSurfaceTexture SurfaceTexture = WGPU_SURFACE_TEXTURE_INIT;
				const bool bHasSurfaceTexture = PresentViewport->EncodePresent(Encoder, PresentCommand.bIsLockedToVsync, SurfaceTexture);
				const uint64 SubmitStart = FPlatformTime::Cycles64();
				Submit();
				const uint64 PresentStart = FPlatformTime::Cycles64();
				if (bHasSurfaceTexture)
				{
					PresentViewport->FinishPresent(SurfaceTexture);
				}

				GSubmitCycles += PresentStart - SubmitStart;
				GPresentCycles += FPlatformTime::Cycles64() - PresentStart;
				LogFrameStats();
				++GCompletedPresents;
				GetPresentEvent()->Trigger();
				break;
			}
			}
		}
		Submit();
	}

	void FReplay::EndFrame()
	{
		++Frame;
		const bool bIsFrameStart = true;
		MakeQueuedPipelinesAhead(bIsFrameStart);
		for (auto It = BindGroups.CreateIterator(); It; ++It)
		{
			if (It->Value.LastUsedFrame + 60 < Frame)
			{
				wgpuBindGroupRelease(It->Value.Group);
				It.RemoveCurrent();
			}
		}
	}

	void FReplay::Shutdown()
	{
		Submit();
		Transient.Release();
		for (TPair<uint64, FCachedBindGroup>& Cached : BindGroups)
		{
			wgpuBindGroupRelease(Cached.Value.Group);
		}
		BindGroups.Empty();
		for (TPair<uint64, WGPUTextureView>& View : DummyTextures)
		{
			wgpuTextureViewRelease(View.Value);
		}
		for (WGPUTexture Texture : DummyTextureHandles)
		{
			wgpuTextureRelease(Texture);
		}
		for (WGPUSampler& Sampler : DummySamplers)
		{
			if (Sampler)
			{
				wgpuSamplerRelease(Sampler);
			}
		}
		delete DummyBuffer;
		delete DummyWritableBuffer;
		if (FillPipeline)
		{
			wgpuComputePipelineRelease(FillPipeline);
		}

		if (CopyPipeline)
		{
			wgpuComputePipelineRelease(CopyPipeline);
		}

		if (OcclusionSet)
		{
			wgpuQuerySetRelease(OcclusionSet);
		}

		if (CopyScratch)
		{
			wgpuBufferRelease(CopyScratch);
		}

		for (FStagingCopy& Copy : StagingCopies)
		{
			wgpuBufferRelease(Copy.Read.Buffer);
		}

		StagingCopies.Empty();
	}

	void ReplayStream(FWebCommandStream& Stream, bool bImmediateContext)
	{
		const uint64 Start = FPlatformTime::Cycles64();
		GetReplay().Execute(Stream, bImmediateContext);
		GReplayCycles += FPlatformTime::Cycles64() - Start;
	}

	void ReplayEndFrame()
	{
		GetReplay().EndFrame();
	}

	void ReplayShutdown()
	{
		GetReplay().Shutdown();
		DropQueuedPipelines();
	}

	WGPUCommandEncoder BeginImmediateEncoder()
	{
		return wgpuDeviceCreateCommandEncoder(GetDevice().Device, nullptr);
	}

	uint64 SubmitImmediateEncoder(WGPUCommandEncoder Encoder)
	{
		WGPUCommandBuffer CommandBuffer = wgpuCommandEncoderFinish(Encoder, nullptr);
		wgpuCommandEncoderRelease(Encoder);
		const uint64 Serial = GetQueue().Submit(CommandBuffer);
		wgpuCommandBufferRelease(CommandBuffer);
		return Serial;
	}

	struct FMapRead
	{
		WGPUBuffer Buffer = nullptr;
		uint64 Offset = 0;
		uint64 Size = 0;
		uint64 MapOffset = 0;
		uint64 MapSize = 0;
		void* Out = nullptr;
		TUniqueFunction<void(bool bMapped)> Done;
	};

	void MapAndReadAsync(WGPUBuffer Buffer, uint64 Offset, uint64 Size, void* Out, TUniqueFunction<void(bool bMapped)>&& Done)
	{
		FMapRead* Read = new FMapRead();
		Read->Buffer = Buffer;
		Read->Offset = Offset;
		Read->Size = Size;
		Read->MapOffset = AlignDown(Offset, 8);
		Read->MapSize = Align(Offset + Size, 4) - Read->MapOffset;
		Read->Out = Out;
		Read->Done = MoveTemp(Done);
		wgpuBufferAddRef(Buffer);

		GetExecutor().BeginPendingCallback();
		WGPUBufferMapCallbackInfo Callback = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
		Callback.mode = ExecutorCallbackMode;
		Callback.userdata1 = Read;
		Callback.callback = [](WGPUMapAsyncStatus Status, WGPUStringView Message, void* UserData1, void* UserData2)
		{
			GetExecutor().EndPendingCallback();
			FMapRead* Read = static_cast<FMapRead*>(UserData1);
			if (Status == WGPUMapAsyncStatus_Success)
			{
				if (Read->Offset == Read->MapOffset && IsAligned(Read->Size, 4))
				{
					wgpuBufferReadMappedRange(Read->Buffer, Read->Offset, Read->Out, Read->Size);
				}
				else
				{
					TArray<uint8> Temp;
					Temp.SetNumUninitialized(Read->MapSize);
					wgpuBufferReadMappedRange(Read->Buffer, Read->MapOffset, Temp.GetData(), Read->MapSize);
					FMemory::Memcpy(Read->Out, Temp.GetData() + (Read->Offset - Read->MapOffset), Read->Size);
				}
				wgpuBufferUnmap(Read->Buffer);
			}
			else
			{
				UE_LOGF(LogWebRHI, Error, "mapAsync failed (%d): %ls", int32(Status), *ToString(Message));
			}
			wgpuBufferRelease(Read->Buffer);
			Read->Done(Status == WGPUMapAsyncStatus_Success);
			delete Read;
		};
		wgpuBufferMapAsync(Buffer, WGPUMapMode_Read, Read->MapOffset, Read->MapSize, Callback);
	}
}
