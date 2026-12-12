// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Ticker.h"
#include "CoreGlobals.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/PlatformTime.h"
#include "RecorderVideoProducer.h"
#include "RenderingThread.h"
#include "TextureResource.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace UE::RealtimeRecorder
{
	namespace Private
	{
		/** Reads a render target once per engine tick, behind whatever the game thread enqueued to draw into it. */
		class FRenderTargetProducer : public IVideoProducer, public TSharedFromThis<FRenderTargetProducer, ESPMode::ThreadSafe>
		{
		public:
			explicit FRenderTargetProducer(UTextureRenderTarget2D& InRenderTarget)
				: RenderTarget(&InRenderTarget)
				, Description(FString::Printf(TEXT("render target %s"), *InRenderTarget.GetName()))
			{
			}

			virtual ~FRenderTargetProducer() override
			{
				if (TickerHandle.IsValid())
				{
					FTSTicker::RemoveTicker(TickerHandle);
				}
			}

			virtual bool Start(const TSharedRef<IVideoFrameReceiver, ESPMode::ThreadSafe>& InReceiver, FString& OutError) override
			{
				if (TickerHandle.IsValid())
				{
					OutError = TEXT("the render target producer is already started");
					return false;
				}
				if (!IsSourceAlive())
				{
					OutError = TEXT("the render target has no resource");
					return false;
				}
				Receiver = InReceiver;
				TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateThreadSafeSP(this, &FRenderTargetProducer::Tick));
				return true;
			}

			virtual void Stop() override
			{
				if (TickerHandle.IsValid())
				{
					FTSTicker::RemoveTicker(TickerHandle);
					TickerHandle.Reset();
				}
				Receiver.Reset();
			}

			virtual FIntPoint GetSourceSize() const override
			{
				const UTextureRenderTarget2D* const Target = RenderTarget.Get();
				if (Target == nullptr)
				{
					return FIntPoint::ZeroValue;
				}
				// Read the game-thread dimensions directly rather than the render-thread resource, which ResizeTarget updates asynchronously.
				return FIntPoint(Target->SizeX, Target->SizeY);
			}

			virtual bool IsSourceAlive() const override
			{
				const UTextureRenderTarget2D* const Target = RenderTarget.Get();
				return Target != nullptr && Target->GetResource() != nullptr;
			}

			virtual FString GetDescription() const override
			{
				return Description;
			}

		private:
			bool Tick(float /*DeltaTime*/)
			{
				UTextureRenderTarget2D* const Target = RenderTarget.Get();
				FTextureRenderTargetResource* const Resource = Target ? Target->GameThread_GetRenderTargetResource() : nullptr;
				if (Resource == nullptr)
				{
					return true;
				}
				FFrameTiming Timing;
				Timing.EngineFrame = GFrameCounter;
				// Linear 8-bit render targets (e.g. RTF_RGBA8 with bForceLinearGamma) lack TexCreate_SRGB; signal the crop pass to gamma-encode to sRGB.
				Timing.bSourceIsLinear = !Target->IsSRGB() && FMath::IsNearlyEqual(Target->GetDisplayGamma(), 1.0f);
				ENQUEUE_RENDER_COMMAND(RealtimeRecorderCaptureRenderTarget)(
					[WeakReceiver = Receiver, Resource, Timing](FRHICommandListImmediate&) mutable
					{
						TSharedPtr<IVideoFrameReceiver, ESPMode::ThreadSafe> PinnedReceiver = WeakReceiver.Pin();
						// Prefer the live RenderTargetTextureRHI when single-sample (so bNeedsTwoCopies targets
						// capture freshly rendered pixels even without UpdateDeferredResource), falling back to
						// TextureRHI (the resolved single-sample SRV) for MSAA render targets.
						FRHITexture* const RenderTargetTexture = Resource->GetRenderTargetTexture().GetReference();
						FRHITexture* const Texture = (RenderTargetTexture != nullptr && RenderTargetTexture->GetDesc().NumSamples == 1)
							? RenderTargetTexture
							: Resource->TextureRHI.GetReference();
						if (!PinnedReceiver.IsValid() || Texture == nullptr)
						{
							return;
						}
						Timing.CaptureSeconds = FPlatformTime::Seconds();
						Timing.SampleSeconds = Timing.CaptureSeconds;
						PinnedReceiver->OnSourceFrame_RenderThread(Texture, FIntRect(FIntPoint::ZeroValue, Texture->GetDesc().Extent), Timing);
					});
				return true;
			}

			TWeakObjectPtr<UTextureRenderTarget2D> RenderTarget;
			FString Description;
			TWeakPtr<IVideoFrameReceiver, ESPMode::ThreadSafe> Receiver;
			FTSTicker::FDelegateHandle TickerHandle;
		};
	}

	TSharedRef<IVideoProducer, ESPMode::ThreadSafe> MakeRenderTargetProducer(UTextureRenderTarget2D& RenderTarget)
	{
		return MakeShared<Private::FRenderTargetProducer, ESPMode::ThreadSafe>(RenderTarget);
	}
}
