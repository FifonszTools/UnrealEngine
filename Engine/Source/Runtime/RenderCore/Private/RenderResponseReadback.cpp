// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderResponseReadback.h"
#include "DynamicRHI.h"
#include "Misc/CoreDelegates.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "RHIGPUReadback.h"

DEFINE_LOG_CATEGORY_STATIC(LogRenderResponseReadback, Log, All);

namespace UE::Renderer::Requests::Readback
{
	namespace
	{
		/** The response's texture for Output, None for the primary output. */
		const FResponseTexture* FindOutput(const FResponse& Response, FName Output)
		{
			const FName Name = Output.IsNone() ? Response.PrimaryOutput : Output;
			return Response.Textures.FindByPredicate([Name](const FResponseTexture& Texture)
			{
				return Texture.Name == Name;
			});
		}

		struct FPendingReadback
		{
			TSharedRef<const FRequest> Request;
			FName Output;
			FSink Sink;
			int32 FramesWithoutResponse = 0;

			/** The response Add took from the queue for EResponseSelection::Latest, otherwise dequeued once a render answers. */
			FResponseHandle Response;
		};

		/**
		 * The readbacks added whose sink hasn't returned yet, so renders without readbacks don't add ProcessResponses' callback.
		 * Decremented only once the sink returned and was destroyed, so Cancel can't return while code of a sink, which may live in an unloading
		 * module, runs.
		 */
		std::atomic<int32> NumUnfinishedReadbacks = 0;

		/**
		 * Set while a sink runs. Sinks can't call Flush or Cancel: with single-threaded rendering these would run inline, amid the loops
		 * finishing readbacks, and couldn't cancel or wait for the readbacks those loops already took on.
		 */
		thread_local bool bInSink = false;

		/** Passes the readback's result to its sink, which is called exactly once per readback. */
		void Finish(FPendingReadback& Pending, const FResult& Result)
		{
			{
				const FSink Sink = MoveTemp(Pending.Sink);
				TGuardValue<bool> InSinkGuard(bInSink, true);
				Sink.Function(Result);
			}
			--NumUnfinishedReadbacks;
		}

		/** Logs why nothing was read back and passes it to the sink. */
		void Fail(FPendingReadback& Pending, EResultCode ResultCode, FText&& Reason)
		{
			UE_LOGF(LogRenderResponseReadback, Warning, "Can't read back the %ls response: %ls", *Pending.Request->Endpoint.ToString(), *Reason.ToString());

			FResult Result;
			Result.ResultCode = ResultCode;
			Result.Reason = MoveTemp(Reason);
			Finish(Pending, Result);
		}

		/** Frames a request may go unanswered, e.g. while its view family isn't rendered, before its readback is dropped. */
		constexpr int32 MaxFramesWithoutResponse = 4;

		/** Rendering thread. The readbacks waiting for a response, see Add. */
		TArray<FPendingReadback> PendingReadbacks;

		FDelegateHandle EndFrameHandle;

		struct FReadback
		{
			explicit FReadback(FPendingReadback&& InPending)
				: Pending(MoveTemp(InPending))
			{
			}

			FPendingReadback Pending;
			FRHIGPUTextureReadback Readback{TEXT("RenderResponseReadback")};
			FInstancedStruct Data;
			EPixelFormat Format = PF_Unknown;
			FIntPoint Size = FIntPoint::ZeroValue;
			int64 StagingBytes = 0;
		};

		/** Rendering thread. The readbacks whose copy is enqueued, oldest first. */
		TArray<TUniquePtr<FReadback>> InFlightReadbacks;

		/** Rendering thread. Staging memory InFlightReadbacks hold. */
		int64 InFlightBytes = 0;

		/** Bytes of staging memory readbacks may hold at once, before the next one waits for the GPU. Multi-sample captures queue many. */
		constexpr int64 MaxInFlightBytes = 256ll << 20;

		/**
		 * Whether Texture is a single-sample, uncompressed, single-plane color 2D texture that can be copied from.
		 * Depth-stencil textures can't be copied by region on D3D12; planar formats have a second plane FPixels can't hold; memoryless
		 * textures have no memory to copy from. The RHI has no copy source flag; presentable textures may still lack copy source usage,
		 * e.g. Vulkan swapchain images.
		 */
		bool IsReadableTexture(const FRHITexture& Texture)
		{
			const EPixelFormat Format = Texture.GetFormat();
			const FPixelFormatInfo& FormatInfo = GPixelFormats[Format];

			return Texture.GetDesc().Dimension == ETextureDimension::Texture2D
				&& !Texture.IsMultisampled()
				&& FormatInfo.BlockSizeX == 1
				&& FormatInfo.BlockSizeY == 1
				&& !IsDepthOrStencilFormat(Format)
				&& Format != PF_NV12
				&& Format != PF_P010
				&& !EnumHasAnyFlags(Texture.GetFlags(), TexCreate_Memoryless | TexCreate_Presentable);
		}

		/** Upper bound of the bytes of the staging texture FRHIGPUTextureReadback creates to copy Size pixels of Format. */
		int64 GetStagingBytes(EPixelFormat Format, FIntPoint Size)
		{
			// Row pitch alignment of staging textures, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT, the largest of the RHIs. D3D12 backs them with buffers
			// laid out with copyable footprints, which RHICalcTexturePlatformSize doesn't report.
			constexpr int64 StagingRowPitchAlignment = 256;

			return Align(int64(Size.X) * GPixelFormats[Format].BlockBytes, StagingRowPitchAlignment) * Size.Y;
		}

		/**
		 * Passes the pixels of the in-flight readbacks whose copy the GPU finished to their sinks, in the order the copies were enqueued.
		 * If bWait, waits for the GPU to finish all of them.
		 */
		void FinishReadbacks(FRHICommandListImmediate& RHICmdList, bool bWait)
		{
			if (InFlightReadbacks.IsEmpty())
			{
				return;
			}

			if (bWait)
			{
				RHICmdList.SubmitAndBlockUntilGPUIdle();
			}

			int32 NumFinished = 0;
			for (; NumFinished < InFlightReadbacks.Num(); ++NumFinished)
			{
				FReadback& Readback = *InFlightReadbacks[NumFinished];
				if (!bWait && !Readback.Readback.IsReady())
				{
					break;
				}

				InFlightBytes -= Readback.StagingBytes;

				FResult Result;
				Result.Data = MoveTemp(Readback.Data);
				Result.Pixels.Format = Readback.Format;
				Result.Pixels.Size = Readback.Size;
				Result.Pixels.Data = static_cast<const uint8*>(Readback.Readback.Lock(Result.Pixels.RowPitchInPixels));
				if (!Result.HasPixels())
				{
					Fail(Readback.Pending, EResultCode::InternalError, INVTEXT("The staging texture couldn't be mapped."));
					continue;
				}

				Finish(Readback.Pending, Result);
				Readback.Readback.Unlock();
			}

			// Releases the staging memory.
			InFlightReadbacks.RemoveAt(0, NumFinished);

			// The GPU is idle, so the released staging textures can be deleted now rather than deferred, before more are allocated.
			if (bWait)
			{
				RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			}
		}

		/**
		 * Enqueues copies of the answered responses of Requests, or of all pending readbacks if Requests is null. Their sinks get the
		 * pixels from FinishReadbacks, once the GPU finished the copies.
		 */
		void ReadPendingResponses(FRHICommandListImmediate& RHICmdList, bool bCountUnanswered, const TArray<TSharedRef<const FRequest>>* Requests = nullptr)
		{
			if (PendingReadbacks.IsEmpty())
			{
				return;
			}

			TArray<FPendingReadback> Pendings = MoveTemp(PendingReadbacks);
			PendingReadbacks.Reset();

			// Each request's response is dequeued once and shared by all its readbacks, e.g. of different outputs.
			// Destroying a handle returns the response to the pool, after the copies below are enqueued; 
			// the GPU copies before later renders write the pooled textures again.
			TMap<const FRequest*, FResponseHandle, TInlineSetAllocator<16>> Responses;

			for (FPendingReadback& Pending : Pendings)
			{
				if (Requests && !Requests->Contains(Pending.Request))
				{
					PendingReadbacks.Add(MoveTemp(Pending));
					continue;
				}

				FResponseHandle* ResponseHandle = Responses.Find(&Pending.Request.Get());
				if (!ResponseHandle)
				{
					// Only the request's first pending readback can hold a response, see Add, so later ones share it.
					ResponseHandle = &Responses.Add(&Pending.Request.Get(), Pending.Response ? MoveTemp(Pending.Response) : Pending.Request->DequeueResponse());
				}
				const FResponseHandle& Response = *ResponseHandle;
				if (!Response)
				{
					if (!bCountUnanswered || (++Pending.FramesWithoutResponse) <= MaxFramesWithoutResponse)
					{
						PendingReadbacks.Add(MoveTemp(Pending));
					}
					else
					{
						Fail(Pending, EResultCode::InternalError, INVTEXT("No render answered the request."));
					}
					continue;
				}

				// Only complete responses are read back: Limited and Partial ones may hold outputs the render didn't write.
				if (Response->ResultCode != EResultCode::Ok)
				{
					Fail(Pending, Response->ResultCode, CopyTemp(Response->Reason));
					continue;
				}

				const FResponseTexture* Output = FindOutput(*Response, Pending.Output);
				if (!Output)
				{
					Fail(Pending, EResultCode::BadRequest, FText::Format(INVTEXT("The endpoint produces no output {0}."), FText::FromName(Pending.Output)));
					continue;
				}

				FRHITexture* Texture = Output->Texture->GetRHI();
				const EPixelFormat Format = Texture->GetFormat();
				if (!IsReadableTexture(*Texture))
				{
					Fail(Pending, EResultCode::NotImplemented, FText::Format(INVTEXT("The output is not a single-sample, uncompressed, single-plane color 2D texture, {0}."), FText::FromString(GPixelFormats[Format].Name)));
					continue;
				}

				// The row pitch is reported in pixels, which can't represent the padded pitch of pixels that don't divide the pitch alignment,
				// e.g. 12-byte PF_R32G32B32F.
				if (!FMath::IsPowerOfTwo(GPixelFormats[Format].BlockBytes))
				{
					Fail(Pending, EResultCode::NotImplemented, FText::Format(INVTEXT("The output's pixel size isn't a power of two, {0}."), FText::FromString(GPixelFormats[Format].Name)));
					continue;
				}

				// Bounds the copies in flight. Finished readbacks' staging textures are freed by the RHI's deferred deletion a few frames
				// later, which this doesn't count; only a GPU wait, which ends with an immediate deletion, can free them sooner.
				const FIntRect Rect = Output->Transform.Viewport;
				const int64 Bytes = GetStagingBytes(Format, Rect.Size());
				if (InFlightBytes > 0 && InFlightBytes + Bytes > MaxInFlightBytes)
				{
					FinishReadbacks(RHICmdList, true);
				}
				InFlightBytes += Bytes;

				FReadback& Readback = *InFlightReadbacks.Add_GetRef(MakeUnique<FReadback>(MoveTemp(Pending)));
				Readback.Data = Response->Data;
				Readback.Format = Format;
				Readback.Size = Rect.Size();
				Readback.StagingBytes = Bytes;

				// Exported responses hold their contents on GPU0, which the readback's lock reads.
				SCOPED_GPU_MASK(RHICmdList, FRHIGPUMask::GPU0());

				// The broker leaves exported response textures in SRVMask.
				RHICmdList.Transition(FRHITransitionInfo(Texture, ERHIAccess::SRVMask, ERHIAccess::CopySrc));
				Readback.Readback.EnqueueCopy(RHICmdList, Texture, FResolveRect(Rect.Min.X, Rect.Min.Y, Rect.Max.X, Rect.Max.Y));
				RHICmdList.Transition(FRHITransitionInfo(Texture, ERHIAccess::CopySrc, ERHIAccess::SRVMask));
			}
		}

		/** Fails the pending readbacks for which ShouldFail returns true. */
		template <typename PredicateType>
		void FailPendingReadbacks(EResultCode ResultCode, const FText& Reason, PredicateType&& ShouldFail)
		{
			TArray<FPendingReadback> Pendings = MoveTemp(PendingReadbacks);
			PendingReadbacks.Reset();
			for (FPendingReadback& Pending : Pendings)
			{
				if (!ShouldFail(Pending))
				{
					PendingReadbacks.Add(MoveTemp(Pending));
					continue;
				}
				Fail(Pending, ResultCode, CopyTemp(Reason));
			}
		}

		void ReadAtEndOfFrame()
		{
			FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
			ReadPendingResponses(RHICmdList, true);
			FinishReadbacks(RHICmdList, false);
		}
	}

	void Add(const TSharedRef<const FRequest>& Request, FName Output, FSink&& Sink, EResponseSelection Selection)
	{
		check(IsInGameThread());

		++NumUnfinishedReadbacks;

		// Enqueued ahead of the render that answers the request, which is enqueued later this frame.
		ENQUEUE_RENDER_COMMAND(AddRenderResponseReadback)(
			[Pending = FPendingReadback{Request, Output, MoveTemp(Sink)}, Selection](FRHICommandListImmediate&) mutable
		{
			if (!EndFrameHandle.IsValid())
			{
				EndFrameHandle = FCoreDelegates::OnEndFrameRT.AddStatic(&ReadAtEndOfFrame);
			}

			// Responses are queued on this thread, so the ones queued so far answer renders enqueued before this readback. They belong
			// to an earlier readback of the request if one still waits. Otherwise Latest keeps the newest, and nobody reads the others back.
			const bool bRequestHasPendingReadback = PendingReadbacks.ContainsByPredicate([&Pending](const FPendingReadback& Other)
			{
				return Other.Request == Pending.Request;
			});
			if (!bRequestHasPendingReadback)
			{
				while (FResponseHandle Response = Pending.Request->DequeueResponse())
				{
					if (Selection == EResponseSelection::Latest)
					{
						Pending.Response = MoveTemp(Response);
					}
				}
			}

			PendingReadbacks.Add(MoveTemp(Pending));
		});
	}

	void ProcessResponses(FRDGBuilder& GraphBuilder)
	{
		check(IsInRenderingThread());

		if (NumUnfinishedReadbacks == 0)
		{
			return;
		}

		GraphBuilder.AddPostExecuteCallback([]
		{
			ReadPendingResponses(FRHICommandListImmediate::Get(), false);
		});
	}

	void Flush(TConstArrayView<TSharedRef<const FRequest>> Requests)
	{
		check(IsInGameThread());
		check(!bInSink);

		if (Requests.IsEmpty())
		{
			return;
		}

		ENQUEUE_RENDER_COMMAND(FlushRenderResponseReadbacks)(
			[Requests = TArray<TSharedRef<const FRequest>>(Requests)](FRHICommandListImmediate& RHICmdList)
		{
			ReadPendingResponses(RHICmdList, false, &Requests);
			FinishReadbacks(RHICmdList, true);
			// The renders enqueued so far have all run, so these requests could only be answered by a later render.
			FailPendingReadbacks(EResultCode::Unavailable, INVTEXT("No render enqueued before the flush answered the request."), [&Requests](const FPendingReadback& Pending)
			{
				return Requests.Contains(Pending.Request);
			});
		});
		FlushRenderingCommands();
	}

	void Cancel(const FText& Reason, const void* SinkOwner)
	{
		check(IsInGameThread());
		check(!bInSink);
		check(SinkOwner);

		if (NumUnfinishedReadbacks == 0)
		{
			return;
		}

		// Runs after the readbacks enqueued so far were added.
		ENQUEUE_RENDER_COMMAND(CancelRenderResponseReadbacks)(
			[Reason, SinkOwner](FRHICommandListImmediate& RHICmdList)
		{
			FailPendingReadbacks(EResultCode::Unavailable, Reason, [SinkOwner](const FPendingReadback& Pending)
			{
				return Pending.Sink.Owner == SinkOwner;
			});
			FinishReadbacks(RHICmdList, true);
		});
		FlushRenderingCommands();
	}
}
