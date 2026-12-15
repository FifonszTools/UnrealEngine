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

		/** Logs why nothing was read back, and returns it as a result. */
		FResult MakeFailure(const FPendingReadback& Pending, EResultCode ResultCode, FText&& Reason)
		{
			UE_LOGF(LogRenderResponseReadback, Warning, "Can't read back the %ls response: %ls", *Pending.Request->Endpoint.ToString(), *Reason.ToString());

			FResult Result;
			Result.ResultCode = ResultCode;
			Result.Reason = MoveTemp(Reason);
			return Result;
		}

		/** Logs why nothing was read back and passes it to the sink. */
		void Fail(FPendingReadback& Pending, EResultCode ResultCode, FText&& Reason)
		{
			Finish(Pending, MakeFailure(Pending, ResultCode, MoveTemp(Reason)));
		}

		/** Frames a request may go unanswered, e.g. while its view family isn't rendered, before its readback is dropped. */
		constexpr int32 MaxFramesWithoutResponse = 4;

		FDelegateHandle EndFrameHandle;

		/** A readback, from Add until its sink got its outcome. */
		struct FReadback
		{
			explicit FReadback(FPendingReadback&& InPending)
				: Pending(MoveTemp(InPending))
			{
			}

			FPendingReadback Pending;
			/** Set once the copy is enqueued. Unset for a Failure: the readback creates a GPU fence. */
			TOptional<FRHIGPUTextureReadback> Readback;
			FInstancedStruct Data;
			EPixelFormat Format = PF_Unknown;
			FIntPoint Size = FIntPoint::ZeroValue;
			int64 StagingBytes = 0;

			/** Set, without a copy, for a readback that failed. */
			TOptional<FResult> Failure;

			/** Still waiting for a response: neither copying nor failed. */
			bool IsWaiting() const
			{
				return !Readback && !Failure;
			}
		};

		/**
		 * Rendering thread. The readbacks whose sink didn't get its outcome yet, in the order they were added. Sinks get their outcomes in this
		 * order, see FSink::Function, e.g. the samples of a capture in render order: a readback still waiting for a response holds back the
		 * outcomes of the readbacks added after it, for at most MaxFramesWithoutResponse frames.
		 */
		TArray<TUniquePtr<FReadback>> Readbacks;

		/** Rendering thread. Whether FinishReadbacks is iterating Readbacks. */
		bool bFinishingReadbacks = false;

		/** Rendering thread. Readbacks added by sinks while FinishReadbacks iterates Readbacks, with their selection, appended after it. */
		TArray<TPair<FPendingReadback, EResponseSelection>> DeferredReadbacks;

		/**
		 * Whether waiting for the GPU frees all copies in flight: no readback waits for a response before one of them, which would hold
		 * back their outcomes, see Readbacks. This includes a readback whose copy isn't enqueued yet.
		 */
		bool CanFreeCopiesInFlight()
		{
			bool bAnyWaiting = false;
			for (const TUniquePtr<FReadback>& Readback : Readbacks)
			{
				if (Readback->IsWaiting())
				{
					bAnyWaiting = true;
				}
				else if (bAnyWaiting && Readback->StagingBytes > 0)
				{
					return false;
				}
			}
			return true;
		}

		/** Sets the readback's failure; its sink gets it in order, see Readbacks. */
		void SetFailure(FReadback& Readback, EResultCode ResultCode, FText&& Reason)
		{
			Readback.Failure = MakeFailure(Readback.Pending, ResultCode, MoveTemp(Reason));
		}

		/** Rendering thread. Staging memory the readbacks with an enqueued copy hold. */
		int64 InFlightBytes = 0;

		/**
		 * Bytes of staging memory readbacks may hold at once, before the next one waits for the GPU. Multi-sample captures queue many.
		 * Copies held back by an earlier readback still waiting for a response stay held, see Readbacks, so this can be exceeded for a few frames.
		 */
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

		/** Passes the readback's failure, or its pixels, to its sink. */
		void Deliver(FReadback& Readback)
		{
			if (Readback.Failure)
			{
				Finish(Readback.Pending, *Readback.Failure);
				return;
			}

			InFlightBytes -= Readback.StagingBytes;

			FResult Result;
			Result.Data = MoveTemp(Readback.Data);
			Result.Pixels.Format = Readback.Format;
			Result.Pixels.Size = Readback.Size;
			Result.Pixels.Data = static_cast<const uint8*>(Readback.Readback->Lock(Result.Pixels.RowPitchInPixels));
			if (!Result.HasPixels())
			{
				Fail(Readback.Pending, EResultCode::InternalError, INVTEXT("The staging texture couldn't be mapped."));
				return;
			}

			Finish(Readback.Pending, Result);
			Readback.Readback->Unlock();
		}

		/** Which outcomes FinishReadbacks passes to the sinks. */
		enum class EDelivery : uint8
		{
			/** In the order the readbacks were added, up to the first one still waiting for a response or for its copy. */
			InOrder,

			/** All available ones, also those held back by an earlier readback, for Flush and Cancel, which wait for their outcomes. */
			Available,
		};

		/**
		 * Passes the outcomes of the failed readbacks and of those whose copy the GPU finished to their sinks, as Delivery allows.
		 * If bWait, waits for the GPU to finish all copies.
		 */
		void AddReadback(FPendingReadback&& Pending, EResponseSelection Selection);

		void FinishReadbacks(FRHICommandListImmediate& RHICmdList, bool bWait, EDelivery Delivery)
		{
			if (Readbacks.IsEmpty())
			{
				return;
			}

			if (bWait)
			{
				RHICmdList.SubmitAndBlockUntilGPUIdle();
			}

			bool bAnyFinished = false;
			{
				TGuardValue<bool> FinishingGuard(bFinishingReadbacks, true);
				for (TUniquePtr<FReadback>& Readback : Readbacks)
				{
					const bool bReady = Readback->Failure || (Readback->Readback && (bWait || Readback->Readback->IsReady()));
					if (!bReady)
					{
						if (Delivery == EDelivery::InOrder)
						{
							break;
						}
						continue;
					}

					Deliver(*Readback);
					// Releases the staging memory.
					Readback.Reset();
					bAnyFinished = true;
				}
			}

			if (bAnyFinished)
			{
				Readbacks.RemoveAll([](const TUniquePtr<FReadback>& Readback)
				{
					return !Readback;
				});
			}

			for (TPair<FPendingReadback, EResponseSelection>& Deferred : DeferredReadbacks)
			{
				AddReadback(MoveTemp(Deferred.Key), Deferred.Value);
			}
			DeferredReadbacks.Reset();

			// The GPU is idle, so the released staging textures can be deleted now rather than deferred, before more are allocated.
			if (bWait)
			{
				RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			}
		}

		/** Adds the readback after the ones added so far, see Add. */
		void AddReadback(FPendingReadback&& Pending, EResponseSelection Selection)
		{
			// Responses are queued on this thread, so the ones queued so far answer renders enqueued before this readback. They belong
			// to an earlier readback of the request if one still waits. Otherwise Latest keeps the newest, and nobody reads the others back.
			const bool bRequestHasPendingReadback = Readbacks.ContainsByPredicate([&Pending](const TUniquePtr<FReadback>& Other)
			{
				return Other->IsWaiting() && Other->Pending.Request == Pending.Request;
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

			Readbacks.Add(MakeUnique<FReadback>(MoveTemp(Pending)));
		}

		/**
		 * Enqueues copies of the answered responses of the waiting readbacks of Requests, or of all waiting readbacks if Requests is null.
		 * Their sinks get the pixels from FinishReadbacks, once the GPU finished the copies.
		 */
		void ReadPendingResponses(FRHICommandListImmediate& RHICmdList, bool bCountUnanswered, const TArray<TSharedRef<const FRequest>>* Requests = nullptr)
		{
			// The FinishReadbacks call below only removes readbacks ahead of the first waiting one, so these stay alive.
			TArray<FReadback*, TInlineAllocator<16>> Waiting;
			for (const TUniquePtr<FReadback>& Readback : Readbacks)
			{
				if (Readback->IsWaiting() && (!Requests || Requests->Contains(Readback->Pending.Request)))
				{
					Waiting.Add(Readback.Get());
				}
			}

			// Each request's response is dequeued once and shared by all its readbacks, e.g. of different outputs.
			// Destroying a handle returns the response to the pool, after the copies below are enqueued; 
			// the GPU copies before later renders write the pooled textures again.
			TMap<const FRequest*, FResponseHandle, TInlineSetAllocator<16>> Responses;

			for (FReadback* Readback : Waiting)
			{
				FPendingReadback& Pending = Readback->Pending;
				FResponseHandle* ResponseHandle = Responses.Find(&Pending.Request.Get());
				if (!ResponseHandle)
				{
					// Only the request's first waiting readback can hold a response, see Add, so later ones share it.
					ResponseHandle = &Responses.Add(&Pending.Request.Get(), Pending.Response ? MoveTemp(Pending.Response) : Pending.Request->DequeueResponse());
				}
				const FResponseHandle& Response = *ResponseHandle;
				if (!Response)
				{
					if (bCountUnanswered && (++Pending.FramesWithoutResponse) > MaxFramesWithoutResponse)
					{
						SetFailure(*Readback, EResultCode::InternalError, INVTEXT("No render answered the request."));
					}
					continue;
				}

				// Only complete responses are read back: Partial ones may hold outputs the render didn't write.
				if (Response->ResultCode != EResultCode::Ok)
				{
					SetFailure(*Readback, Response->ResultCode, CopyTemp(Response->Reason));
					continue;
				}

				const FResponseTexture* Output = FindOutput(*Response, Pending.Output);
				if (!Output)
				{
					SetFailure(*Readback, EResultCode::BadRequest, FText::Format(INVTEXT("The endpoint produces no output {0}."), FText::FromName(Pending.Output)));
					continue;
				}

				FRHITexture* Texture = Output->Texture->GetRHI();
				const EPixelFormat Format = Texture->GetFormat();
				if (!IsReadableTexture(*Texture))
				{
					SetFailure(*Readback, EResultCode::NotImplemented, FText::Format(INVTEXT("The output is not a single-sample, uncompressed, single-plane color 2D texture, {0}."), FText::FromString(GPixelFormats[Format].Name)));
					continue;
				}

				// The row pitch is reported in pixels, which can't represent the padded pitch of pixels that don't divide the pitch alignment,
				// e.g. 12-byte PF_R32G32B32F.
				if (!FMath::IsPowerOfTwo(GPixelFormats[Format].BlockBytes))
				{
					SetFailure(*Readback, EResultCode::NotImplemented, FText::Format(INVTEXT("The output's pixel size isn't a power of two, {0}."), FText::FromString(GPixelFormats[Format].Name)));
					continue;
				}

				// Bounds the copies in flight. Finished readbacks' staging textures are freed by the RHI's deferred deletion a few frames
				// later, which this doesn't count; only a GPU wait, which ends with an immediate deletion, can free them sooner.
				const FIntRect Rect = Output->Transform.Viewport;
				const int64 Bytes = GetStagingBytes(Format, Rect.Size());
				if (InFlightBytes > 0 && InFlightBytes + Bytes > MaxInFlightBytes && CanFreeCopiesInFlight())
				{
					FinishReadbacks(RHICmdList, true, EDelivery::InOrder);
				}
				InFlightBytes += Bytes;

				Readback->Data = Response->Data;
				Readback->Format = Format;
				Readback->Size = Rect.Size();
				Readback->StagingBytes = Bytes;

				// Exported responses hold their contents on GPU0, which the readback's lock reads.
				SCOPED_GPU_MASK(RHICmdList, FRHIGPUMask::GPU0());

				// The broker leaves exported response textures in SRVMask.
				RHICmdList.Transition(FRHITransitionInfo(Texture, ERHIAccess::SRVMask, ERHIAccess::CopySrc));
				Readback->Readback.Emplace(TEXT("RenderResponseReadback"));
				Readback->Readback->EnqueueCopy(RHICmdList, Texture, FResolveRect(Rect.Min.X, Rect.Min.Y, Rect.Max.X, Rect.Max.Y));
				RHICmdList.Transition(FRHITransitionInfo(Texture, ERHIAccess::CopySrc, ERHIAccess::SRVMask));
			}
		}

		/** Fails the waiting readbacks for which ShouldFail returns true. */
		template <typename PredicateType>
		void FailWaitingReadbacks(EResultCode ResultCode, const FText& Reason, PredicateType&& ShouldFail)
		{
			for (const TUniquePtr<FReadback>& Readback : Readbacks)
			{
				if (Readback->IsWaiting() && ShouldFail(Readback->Pending))
				{
					SetFailure(*Readback, ResultCode, CopyTemp(Reason));
				}
			}
		}

		void ReadAtEndOfFrame()
		{
			FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
			ReadPendingResponses(RHICmdList, true);
			FinishReadbacks(RHICmdList, false, EDelivery::InOrder);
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

			// A sink adding a readback runs this immediately without a rendering thread, while FinishReadbacks iterates Readbacks.
			if (bFinishingReadbacks)
			{
				DeferredReadbacks.Emplace(MoveTemp(Pending), Selection);
				return;
			}
			AddReadback(MoveTemp(Pending), Selection);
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
			// The renders enqueued so far have all run, so these requests could only be answered by a later render.
			FailWaitingReadbacks(EResultCode::Unavailable, INVTEXT("No render enqueued before the flush answered the request."), [&Requests](const FPendingReadback& Pending)
			{
				return Requests.Contains(Pending.Request);
			});
			FinishReadbacks(RHICmdList, true, EDelivery::Available);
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
			FailWaitingReadbacks(EResultCode::Unavailable, Reason, [SinkOwner](const FPendingReadback& Pending)
			{
				return Pending.Sink.Owner == SinkOwner;
			});
			FinishReadbacks(RHICmdList, true, EDelivery::Available);
		});
		FlushRenderingCommands();
	}
}
