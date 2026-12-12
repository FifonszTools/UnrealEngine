// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <atomic>
#include "CoreGlobals.h"
#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "Layout/ArrangedChildren.h"
#include "Layout/WidgetPath.h"
#include "Misc/ScopeLock.h"
#include "RealtimeRecorderLog.h"
#include "RecorderVideoProducer.h"
#include "Rendering/RenderingCommon.h"
#include "RenderingThread.h"
#include "Rendering/SlateRenderer.h"
#include "RHIResources.h"
#include "Slate/SceneViewport.h"
#include "Slate/SlateViewportProvider.h"
#include "UnrealClient.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"

namespace UE::RealtimeRecorder
{
	namespace Private
	{
		/** Shared state of both capture points: the target viewport client and the receiver. */
		class FGameViewportProducerBase : public IVideoProducer
		{
		public:
			explicit FGameViewportProducerBase(UGameViewportClient& InViewportClient)
				: ViewportClient(&InViewportClient)
			{
			}

			virtual FIntPoint GetSourceSize() const override
			{
				const UGameViewportClient* const Client = ViewportClient.Get();
				return Client && Client->Viewport ? Client->Viewport->GetRenderTargetTextureSizeXY() : FIntPoint::ZeroValue;
			}

			virtual bool IsSourceAlive() const override
			{
				const UGameViewportClient* const Client = ViewportClient.Get();
				return Client != nullptr && Client->Viewport != nullptr;
			}

		protected:
			TWeakObjectPtr<UGameViewportClient> ViewportClient;
			TWeakPtr<IVideoFrameReceiver, ESPMode::ThreadSafe> Receiver;
		};

		/**
		 * An SViewport's region of its window's back buffer, from FSlateRenderer::OnBackBufferReadyToPresent: UI and debug
		 * canvas included. Records game viewports and, through MakeSlateViewportProducer, editor viewports.
		 */
		class FPresentedViewportProducer : public IVideoProducer, public TSharedFromThis<FPresentedViewportProducer, ESPMode::ThreadSafe>
		{
		public:
			using FWidgetGetter = TFunction<TSharedPtr<SViewport>()>;

			FPresentedViewportProducer(FWidgetGetter InGetWidget, TFunction<FIntPoint()> InGetSize, FString InDescription)
				: GetWidget(MoveTemp(InGetWidget))
				, GetSize(MoveTemp(InGetSize))
				, Description(MoveTemp(InDescription))
			{
			}

			virtual FIntPoint GetSourceSize() const override
			{
				return GetSize();
			}

			virtual bool Start(const TSharedRef<IVideoFrameReceiver, ESPMode::ThreadSafe>& InReceiver, FString& OutError) override
			{
				if (PreTickHandle.IsValid() || BackBufferHandle.IsValid())
				{
					OutError = TEXT("this viewport producer is already started");
					return false;
				}
				FSlateRenderer* const Renderer = FSlateApplication::IsInitialized() ? FSlateApplication::Get().GetRenderer() : nullptr;
				if (Renderer == nullptr)
				{
					OutError = TEXT("Slate has no renderer, so nothing is presented; use the Rendered capture point");
					return false;
				}
				const TSharedPtr<SViewport> Widget = GetWidget();
				if (!Widget.IsValid())
				{
					OutError = TEXT("the viewport has no Slate widget");
					return false;
				}
				const TSharedPtr<SWindow> Window = FSlateApplication::Get().FindWidgetWindow(Widget.ToSharedRef());
				if (Window.IsValid() && Window->GetIsHDR())
				{
					OutError = TEXT("presented capture requires an SDR window; use the Rendered capture point for HDR displays");
					return false;
				}
				{
					FScopeLock Lock(&RegionLock);
					Receiver = InReceiver;
				}
				UpdateCaptureRegion();
				PreTickHandle = FSlateApplication::Get().OnPreTick().AddSP(this, &FPresentedViewportProducer::OnSlatePreTick);
				BackBufferHandle = Renderer->OnBackBufferReadyToPresent().AddSP(this, &FPresentedViewportProducer::OnBackBufferReadyToPresent);
				return true;
			}

			virtual void Stop() override
			{
				if (FSlateApplication::IsInitialized())
				{
					FSlateApplication::Get().OnPreTick().Remove(PreTickHandle);
					if (FSlateRenderer* const Renderer = FSlateApplication::Get().GetRenderer())
					{
						Renderer->OnBackBufferReadyToPresent().Remove(BackBufferHandle);
					}
				}
				PreTickHandle.Reset();
				BackBufferHandle.Reset();
				{
					FScopeLock Lock(&RegionLock);
					Receiver.Reset();
				}
			}

			virtual bool IsSourceAlive() const override
			{
				// A hidden viewport leaves a gap; only a closed one ends the recording.
				return GetWidget().IsValid();
			}

			virtual FString GetDescription() const override
			{
				return Description;
			}

		private:
			void OnSlatePreTick(float /*DeltaTime*/)
			{
				UpdateCaptureRegion();
			}

			void UpdateCaptureRegion()
			{
				// After FVideoProducerViewportBase::CalculateCaptureRegion in PixelStreaming2: the viewport widget's arranged
				// geometry within its window is its rectangle in the window's back buffer.
				FIntRect NewRect;
				const SWindow* NewWindow = nullptr;
				{
					const TSharedPtr<SViewport> ViewportWidget = GetWidget();
					const TSharedPtr<SWindow> Window = ViewportWidget.IsValid() ? FSlateApplication::Get().FindWidgetWindow(ViewportWidget.ToSharedRef()) : nullptr;
					if (Window.IsValid())
					{
						FArrangedChildren JustWindow(EVisibility::Visible);
						JustWindow.AddWidget(FArrangedWidget(Window.ToSharedRef(), Window->GetWindowGeometryInWindow()));
						FWidgetPath WidgetPath(Window.ToSharedRef(), JustWindow);
						if (WidgetPath.ExtendPathTo(FWidgetMatcher(ViewportWidget.ToSharedRef()), EVisibility::Visible))
						{
							const FArrangedWidget Arranged = WidgetPath.FindArrangedWidget(ViewportWidget.ToSharedRef()).Get(FArrangedWidget::GetNullWidget());
							const FSlateRect Bounds = Arranged.Geometry.GetRenderBoundingRect();
							NewRect = FIntRect(FMath::RoundToInt(Bounds.Left), FMath::RoundToInt(Bounds.Top),
								FMath::RoundToInt(Bounds.Right), FMath::RoundToInt(Bounds.Bottom));
							NewWindow = Window.Get();
						}
					}
				}
				FScopeLock Lock(&RegionLock);
				CaptureRect = NewRect;
				CaptureWindow = NewWindow;
			}

			void OnBackBufferReadyToPresent(SWindow& Window, ISlateViewportProvider& ViewportProvider)
			{
				FIntRect Rect;
				TSharedPtr<IVideoFrameReceiver, ESPMode::ThreadSafe> PinnedReceiver;
				{
					FScopeLock Lock(&RegionLock);
					if (CaptureWindow != &Window || CaptureRect.IsEmpty())
					{
						return;
					}
					Rect = CaptureRect;
					PinnedReceiver = Receiver.Pin();
				}
				FRHITexture* const BackBuffer = ViewportProvider.GetBackBufferResource();
				if (BackBuffer == nullptr || BackBuffer->GetDesc().Dimension != ETextureDimension::Texture2D || !PinnedReceiver.IsValid())
				{
					return;
				}
				Rect.Clip(FIntRect(FIntPoint::ZeroValue, BackBuffer->GetDesc().Extent));
				FFrameTiming Timing;
				Timing.CaptureSeconds = FPlatformTime::Seconds();
				Timing.EngineFrame = GFrameCounterRenderThread;
				Timing.SampleSeconds = Timing.CaptureSeconds;
				PinnedReceiver->OnSourceFrame_RenderThread(BackBuffer, Rect, Timing);
			}

			FWidgetGetter GetWidget;
			TFunction<FIntPoint()> GetSize;
			FString Description;
			TWeakPtr<IVideoFrameReceiver, ESPMode::ThreadSafe> Receiver;
			FCriticalSection RegionLock;
			FIntRect CaptureRect;
			const SWindow* CaptureWindow = nullptr;
			FDelegateHandle PreTickHandle;
			FDelegateHandle BackBufferHandle;
		};

		/** The viewport's own render target after each draw, from UGameViewportClient::OnViewportRendered. */
		class FRenderedViewportProducer : public FGameViewportProducerBase, public TSharedFromThis<FRenderedViewportProducer, ESPMode::ThreadSafe>
		{
		public:
			using FGameViewportProducerBase::FGameViewportProducerBase;

			virtual bool Start(const TSharedRef<IVideoFrameReceiver, ESPMode::ThreadSafe>& InReceiver, FString& OutError) override
			{
				if (RenderedHandle.IsValid())
				{
					OutError = TEXT("this viewport producer is already started");
					return false;
				}
				if (!IsSourceAlive())
				{
					OutError = TEXT("the game viewport client has no viewport");
					return false;
				}
				Receiver = InReceiver;
				TargetViewport = ViewportClient->Viewport;
				RenderedHandle = UGameViewportClient::OnViewportRendered().AddSP(this, &FRenderedViewportProducer::OnViewportRendered);
				return true;
			}

			virtual void Stop() override
			{
				UGameViewportClient::OnViewportRendered().Remove(RenderedHandle);
				RenderedHandle.Reset();
				TargetViewport = nullptr;
				Receiver.Reset();
			}

			virtual bool IsSourceAlive() const override
			{
				const UGameViewportClient* const Client = ViewportClient.Get();
				return Client != nullptr && Client->Viewport != nullptr && (TargetViewport == nullptr || Client->Viewport == TargetViewport);
			}

			virtual FString GetDescription() const override
			{
				return TEXT("the rendered game viewport");
			}

		private:
			void OnViewportRendered(FViewport* Viewport)
			{
				// The address alone is not the identity: a destroyed viewport can leave its address to another one.
				const UGameViewportClient* const Client = ViewportClient.Get();
				if (Viewport != TargetViewport || Client == nullptr || Client->Viewport != Viewport || Viewport->GetClient() != Client)
				{
					return;
				}
				const FIntPoint Size = Viewport->GetRenderTargetTextureSizeXY();
				FFrameTiming Timing;
				Timing.EngineFrame = GFrameCounter;
				// Behind this draw's scene and canvas commands; destroying the viewport flushes rendering commands first.
				ENQUEUE_RENDER_COMMAND(RealtimeRecorderCaptureRendered)(
					[WeakReceiver = Receiver, Viewport, Size, Timing, bWarned = bWarnedUnsupportedDimension](FRHICommandListImmediate&) mutable
					{
						TSharedPtr<IVideoFrameReceiver, ESPMode::ThreadSafe> PinnedReceiver = WeakReceiver.Pin();
						const FTextureRHIRef Source = Viewport->GetRenderTargetTexture();
						if (!PinnedReceiver.IsValid() || !Source.IsValid())
						{
							return;
						}
						if (Source->GetDesc().Dimension != ETextureDimension::Texture2D)
						{
							if (!bWarned->exchange(true))
							{
								UE_LOGF(LogRealtimeRecorder, Warning, "Skipping non-2D viewport render target (dimension %d); rendered viewport capture requires a 2D texture.",
									static_cast<int32>(Source->GetDesc().Dimension));
							}
							return;
						}
						FIntRect Rect(FIntPoint::ZeroValue, Size);
						Rect.Clip(FIntRect(FIntPoint::ZeroValue, Source->GetDesc().Extent));
						Timing.CaptureSeconds = FPlatformTime::Seconds();
						Timing.SampleSeconds = Timing.CaptureSeconds;
						PinnedReceiver->OnSourceFrame_RenderThread(Source.GetReference(), Rect, Timing);
					});
			}

			FViewport* TargetViewport = nullptr;
			FDelegateHandle RenderedHandle;
			TSharedRef<std::atomic<bool>> bWarnedUnsupportedDimension = MakeShared<std::atomic<bool>>(false);
		};
	}

	TSharedRef<IVideoProducer, ESPMode::ThreadSafe> MakeGameViewportProducer(UGameViewportClient& ViewportClient, ECapturePoint CapturePoint)
	{
		if (CapturePoint == ECapturePoint::Rendered)
		{
			return MakeShared<Private::FRenderedViewportProducer, ESPMode::ThreadSafe>(ViewportClient);
		}
		const TWeakObjectPtr<UGameViewportClient> WeakClient(&ViewportClient);
		return MakeShared<Private::FPresentedViewportProducer, ESPMode::ThreadSafe>(
			[WeakClient]() -> TSharedPtr<SViewport>
			{
				const UGameViewportClient* const Client = WeakClient.Get();
				return Client && Client->Viewport ? Client->GetGameViewportWidget() : nullptr;
			},
			[WeakClient]()
			{
				const UGameViewportClient* const Client = WeakClient.Get();
				return Client && Client->Viewport ? Client->Viewport->GetSizeXY() : FIntPoint::ZeroValue;
			},
			TEXT("the presented game viewport"));
	}

	TSharedRef<IVideoProducer, ESPMode::ThreadSafe> MakeSlateViewportProducer(const TSharedRef<SViewport>& ViewportWidget, const FString& Description)
	{
		const TWeakPtr<SViewport> WeakWidget = ViewportWidget;
		return MakeShared<Private::FPresentedViewportProducer, ESPMode::ThreadSafe>(
			[WeakWidget]() { return WeakWidget.Pin(); },
			[WeakWidget]()
			{
				const TSharedPtr<SViewport> Widget = WeakWidget.Pin();
				const TSharedPtr<ISlateViewport> Interface = Widget.IsValid() ? Widget->GetViewportInterface().Pin() : nullptr;
				return Interface.IsValid() ? Interface->GetSize() : FIntPoint::ZeroValue;
			},
			Description);
	}
}
