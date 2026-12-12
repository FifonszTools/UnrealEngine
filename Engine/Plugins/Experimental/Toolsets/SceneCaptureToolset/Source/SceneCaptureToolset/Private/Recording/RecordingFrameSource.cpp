// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Recording/RecordingFrameSource.h"

#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "Engine/EngineTypes.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/App.h"
#if WITH_SCENECAPTURE_REALTIME_RECORDER
#include "RealtimeRecorderTypes.h"
#include "RecorderVideoProducer.h"
#endif
#include "SceneCaptureRecordingTypes.h"
#include "Slate/SceneViewport.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"

#if WITH_EDITOR
#include "EditorViewportClient.h"
#include "Internationalization/Text.h"
#include "Recording/EditorViewportRegistry.h"
#include "SEditorViewport.h"
#endif

#define LOCTEXT_NAMESPACE "SceneCaptureRecordingFrameSource"

namespace UE::SceneCaptureToolset::Recording
{
	namespace
	{
#if WITH_SCENECAPTURE_REALTIME_RECORDER
#if WITH_EDITOR
		/** Shown in the viewport's options menu while the override holds; also the key the override is removed by. */
		FText GetRealtimeOverrideName()
		{
			return LOCTEXT("RealtimeOverride", "Viewport recording");
		}
#endif

		/** r.SceneCaptureToolset.MaxResolution, which SceneCaptureToolset.cpp defines. */
		int32 GetMaxResolutionCVar()
		{
			static IConsoleVariable* const CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.SceneCaptureToolset.MaxResolution"));
			return CVar ? FMath::Max(1, CVar->GetInt()) : 4096;
		}
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER

		// A frame size every H.264 backend takes in either orientation (the Microsoft MFT's maximum is the tightest).
		constexpr int32 MaxEncoderLongEdge = 4096;
		constexpr int32 MaxEncoderShortEdge = 2304;

#if WITH_SCENECAPTURE_REALTIME_RECORDER
		/** Whether Slate draws InWindow, which it skips while the window is hidden or minimized. */
		bool CanWindowPresent(const SWindow& InWindow)
		{
			return InWindow.IsVisible() && !InWindow.IsWindowMinimized();
		}

		/**
		 * A viewport recorded through the Realtime Recorder. For presented capture, the producer follows the viewport
		 * across windows and sizes, and this source reports when nothing presents it.
		 */
		class FViewportFrameSource final : public IRecordingFrameSource
		{
		public:
			FViewportFrameSource(const TSharedRef<FSceneViewport>& InViewport, const TSharedRef<SViewport>& InViewportWidget,
				FIntPoint InOutputSize, FString&& InViewportName, TArray<FString>&& InWarnings)
				: Viewport(InViewport)
				, ViewportWidget(InViewportWidget)
				, ViewportName(MoveTemp(InViewportName))
				, OutputSize(InOutputSize)
				, PendingWarnings(MoveTemp(InWarnings))
			{
			}

			virtual ~FViewportFrameSource() override
			{
#if WITH_EDITOR
				RemoveRealtimeOverride();
#endif
			}

			void SetGameViewport(UWorld& InWorld, UGameViewportClient& InGameViewportClient, bool bInCaptureRenderedFrames)
			{
				World = &InWorld;
				GameViewportClient = &InGameViewportClient;
				bCaptureRenderedFrames = bInCaptureRenderedFrames;
				const UE::RealtimeRecorder::ECapturePoint CapturePoint = bCaptureRenderedFrames
					? UE::RealtimeRecorder::ECapturePoint::Rendered
					: UE::RealtimeRecorder::ECapturePoint::Presented;
				Producer = UE::RealtimeRecorder::MakeGameViewportProducer(InGameViewportClient, CapturePoint);
			}

#if WITH_EDITOR
			/** Also makes the viewport realtime until capture stops: a non-realtime client redraws only when invalidated. */
			void SetEditorViewport(const TSharedRef<SEditorViewport>& InEditorViewport)
			{
				EditorViewport = InEditorViewport;
				bRecordsEditorViewport = true;
				if (const TSharedPtr<FEditorViewportClient> Client = InEditorViewport->GetViewportClient())
				{
					Client->AddRealtimeOverride(true, GetRealtimeOverrideName());
					RealtimeOverrideClient = Client;
				}
				if (const TSharedPtr<SViewport> Widget = ViewportWidget.Pin())
				{
					Producer = UE::RealtimeRecorder::MakeSlateViewportProducer(Widget.ToSharedRef(), ViewportName);
				}
			}
#endif

			virtual FIntPoint GetOutputSize() const override
			{
				return OutputSize;
			}

			virtual bool IsAlive() const override
			{
				if (!Viewport.IsValid() || !ViewportWidget.IsValid())
				{
					return false;
				}
#if WITH_EDITOR
				// Closing an asset editor destroys its viewport widget, while the window, if it was docked, lives on.
				if (bRecordsEditorViewport && !EditorViewport.IsValid())
				{
					return false;
				}
#endif
				if (World.IsExplicitlyNull())
				{
					return true;
				}
				const UWorld* const PinnedWorld = World.Get();
				return PinnedWorld && !PinnedWorld->bIsTearingDown;
			}

			virtual TSharedRef<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe> GetProducer() override
			{
				return Producer.ToSharedRef();
			}

			virtual void Tick() override
			{
				if (bStopped || bCaptureRenderedFrames)
				{
					return;
				}
				const TSharedPtr<SWindow> Window = FindPresentingAncestorWindow();
				if (!Window)
				{
#if WITH_DEV_AUTOMATION_TESTS
					++Counters.HiddenSkips;
#endif
					if (!bWarnedHidden)
					{
						bWarnedHidden = true;
						PendingWarnings.Add(TEXT("The viewport was hidden for part of the recording, so the video has a gap."));
					}
					return;
				}
#if WITH_DEV_AUTOMATION_TESTS
				++Counters.ShownTicks;
#endif
				const TSharedPtr<SWindow> Previous = LastWindow.Pin();
				if (Previous && Previous != Window && !bWarnedWindowMove)
				{
					bWarnedWindowMove = true;
					PendingWarnings.Add(TEXT("The viewport moved to another window while recording."));
				}
				LastWindow = Window;
			}

			virtual void CollectWarnings(TArray<FString>& OutWarnings) override
			{
				OutWarnings.Append(MoveTemp(PendingWarnings));
				PendingWarnings.Reset();
			}

			virtual void Stop() override
			{
				if (bStopped)
				{
					return;
				}
				bStopped = true;
#if WITH_EDITOR
				RemoveRealtimeOverride();
#endif
			}

			virtual void AttachOverlay(const TSharedRef<SWidget>& Widget) override
			{
				if (UGameViewportClient* const Client = GameViewportClient.Get())
				{
					// Above game UI, so the indicator cannot be covered by it.
					Client->AddViewportWidgetContent(Widget, 1000);
				}
#if WITH_EDITOR
				else if (const TSharedPtr<SEditorViewport> PinnedEditorViewport = EditorViewport.Pin())
				{
					PinnedEditorViewport->AddOverlayWidget(Widget);
				}
#endif
			}

			virtual void DetachOverlay(const TSharedRef<SWidget>& Widget) override
			{
				if (UGameViewportClient* const Client = GameViewportClient.Get())
				{
					Client->RemoveViewportWidgetContent(Widget);
				}
#if WITH_EDITOR
				else if (const TSharedPtr<SEditorViewport> PinnedEditorViewport = EditorViewport.Pin())
				{
					PinnedEditorViewport->RemoveOverlayWidget(Widget);
				}
#endif
			}

			virtual TOptional<FVector2D> GetViewportTopRightOnScreen() const override
			{
				const TSharedPtr<SViewport> PinnedWidget = ViewportWidget.Pin();
				if (!PinnedWidget)
				{
					return {};
				}
				// Absolute space is desktop space for the widgets of a top-level window.
				return FVector2D(PinnedWidget->GetTickSpaceGeometry().GetAbsolutePositionAtCoordinates(FVector2f(1.0f, 0.0f)));
			}

			virtual FString GetViewportName() const override
			{
				return ViewportName;
			}

#if WITH_DEV_AUTOMATION_TESTS
			virtual FFrameSourceTestCounters GetCountersForTesting() const override
			{
				return Counters;
			}
#endif

		private:
			/**
			 * The window at the root of the viewport widget's parent chain, or null if the chain ends short of one, a widget
			 * on it is not visible, or the window cannot present: a background tab, mid-drag, or a hidden or minimized window.
			 */
			TSharedPtr<SWindow> FindPresentingAncestorWindow() const
			{
				for (TSharedPtr<SWidget> Widget = ViewportWidget.Pin(); Widget; Widget = Widget->GetParentWidget())
				{
					if (!Widget->GetVisibility().IsVisible())
					{
						return nullptr;
					}
					if (Widget->Advanced_IsWindow())
					{
						TSharedPtr<SWindow> Window = StaticCastSharedPtr<SWindow>(Widget);
						return CanWindowPresent(*Window) ? Window : nullptr;
					}
				}
				return nullptr;
			}

#if WITH_EDITOR
			/** Removes the override SetEditorViewport added, once; a client that has gone away is left alone. */
			void RemoveRealtimeOverride()
			{
				if (const TSharedPtr<FEditorViewportClient> Client = RealtimeOverrideClient.Pin())
				{
					// Unchecked, since the user can clear overrides from the viewport's options menu while recording.
					Client->RemoveRealtimeOverride(GetRealtimeOverrideName(), false);
				}
				RealtimeOverrideClient.Reset();
			}
#endif

			TWeakPtr<FSceneViewport> Viewport;
			TWeakPtr<SViewport> ViewportWidget;
			TWeakPtr<SWindow> LastWindow;
			/** Explicitly null for EditorViewport, which has no world to outlive. */
			TWeakObjectPtr<UWorld> World;
			TWeakObjectPtr<UGameViewportClient> GameViewportClient;
#if WITH_EDITOR
			/** Hosts the overlays for EditorViewport, level or asset editor alike. */
			TWeakPtr<SEditorViewport> EditorViewport;
			bool bRecordsEditorViewport = false;
			/**
			 * The client given the realtime override, held weakly by itself rather than through EditorViewport: an asset
			 * editor's toolkit can keep its client alive after the widget closes, and the override must not outlive capture.
			 */
			TWeakPtr<FEditorViewportClient> RealtimeOverrideClient;
#endif
			TSharedPtr<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe> Producer;
			const FString ViewportName;
			const FIntPoint OutputSize;
#if WITH_DEV_AUTOMATION_TESTS
			FFrameSourceTestCounters Counters;
#endif
			TArray<FString> PendingWarnings;
			bool bCaptureRenderedFrames = false;
			bool bWarnedWindowMove = false;
			bool bWarnedHidden = false;
			bool bStopped = false;
		};
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
	}

	FIntPoint ComputeRecordingOutputSize(FIntPoint ViewportSize, int32 MaxResolution, int32 CVarMax, TArray<FString>& OutWarnings)
	{
		if (ViewportSize.X <= 0 || ViewportSize.Y <= 0)
		{
			return FIntPoint::ZeroValue;
		}
		const int32 LongestEdge = FMath::Max(ViewportSize.X, ViewportSize.Y);
		const int32 Limit = FMath::Min(MaxResolution, CVarMax);
		FIntPoint Size = ViewportSize;
		if (LongestEdge > Limit)
		{
			// Integer arithmetic, so the longest edge lands on Limit exactly.
			Size.X = static_cast<int32>(static_cast<int64>(ViewportSize.X) * Limit / LongestEdge);
			Size.Y = static_cast<int32>(static_cast<int64>(ViewportSize.Y) * Limit / LongestEdge);
			// Scaling to the caller's own MaxResolution is what they asked for; only the configured cap overriding it is news.
			if (MaxResolution > CVarMax)
			{
				OutWarnings.Add(FString::Printf(TEXT("MaxResolution clamped from %d to %d by r.SceneCaptureToolset.MaxResolution."), MaxResolution, CVarMax));
			}
		}
		// Fitted inside the encoder limit keeping aspect, with whichever edge binds landing on it exactly.
		const bool bLandscape = Size.X >= Size.Y;
		const int64 LongEdge = bLandscape ? Size.X : Size.Y;
		const int64 ShortEdge = bLandscape ? Size.Y : Size.X;
		if (LongEdge > MaxEncoderLongEdge || ShortEdge > MaxEncoderShortEdge)
		{
			const FIntPoint Unclamped = Size;
			int64 FittedLong = MaxEncoderLongEdge;
			int64 FittedShort = ShortEdge * MaxEncoderLongEdge / LongEdge;
			if (LongEdge * MaxEncoderShortEdge < ShortEdge * MaxEncoderLongEdge)
			{
				FittedShort = MaxEncoderShortEdge;
				FittedLong = LongEdge * MaxEncoderShortEdge / ShortEdge;
			}
			Size = bLandscape
				? FIntPoint(static_cast<int32>(FittedLong), static_cast<int32>(FittedShort))
				: FIntPoint(static_cast<int32>(FittedShort), static_cast<int32>(FittedLong));
			OutWarnings.Add(FString::Printf(TEXT("The output size %dx%d was clamped to %dx%d, because %dx%d is the largest frame every H.264 encoder takes."),
				Unclamped.X, Unclamped.Y, Size.X & ~1, Size.Y & ~1, MaxEncoderLongEdge, MaxEncoderShortEdge));
		}
		// H.264 encodes 4:2:0, which needs even dimensions.
		Size.X &= ~1;
		Size.Y &= ~1;
		return Size;
	}

	TUniquePtr<IRecordingFrameSource> CreateViewportFrameSource(const FSceneCaptureRecordingOptions& Options, FIntPoint& OutOutputSize, FString& OutError)
	{
		check(IsInGameThread());
		OutOutputSize = FIntPoint::ZeroValue;
#if !WITH_SCENECAPTURE_REALTIME_RECORDER
		OutError = TEXT("Viewport recording needs the Realtime Recorder, which this target does not build.");
		return nullptr;
#else

		const bool bCaptureRenderedFrames = Options.CapturePoint == ESceneCaptureRecordingCapturePoint::Rendered;
		TSharedPtr<FSceneViewport> SceneViewport;
		UWorld* World = nullptr;
		UGameViewportClient* GameViewportClient = nullptr;
		FString ViewportName;
#if WITH_EDITOR
		TSharedPtr<SEditorViewport> EditorViewport;
#endif

		if (Options.Source == ESceneCaptureRecordingSource::GameViewport)
		{
			World = Options.World;
			if (!World)
			{
				OutError = TEXT("GameViewport recording needs World, a PIE or Game world from ListWorlds; World is null.");
				return nullptr;
			}
			if (!IsValid(World) || !GEngine || !GEngine->GetWorldContextFromWorld(World))
			{
				OutError = TEXT("GameViewport recording needs a live World; the given World is no longer in the engine's world list. Use a world from ListWorlds.");
				return nullptr;
			}
			if (World->WorldType != EWorldType::PIE && World->WorldType != EWorldType::Game)
			{
				OutError = FString::Printf(TEXT("GameViewport recording needs a PIE or Game world; World %s is of type %s. Use EditorViewport to record the level editor."),
					*World->GetMapName(), LexToString(World->WorldType));
				return nullptr;
			}
			GameViewportClient = World->GetGameViewport();
			const TSharedPtr<SViewport> GameViewportWidget = GameViewportClient ? GameViewportClient->GetGameViewportWidget() : nullptr;
			if (GameViewportWidget)
			{
				SceneViewport = StaticCastSharedPtr<FSceneViewport>(GameViewportWidget->GetViewportInterface().Pin());
			}
			if (!SceneViewport)
			{
				OutError = FString::Printf(TEXT("The %s world %s has no game viewport to record. Start PIE in a viewport or window, or run in Game mode."),
					LexToString(World->WorldType), *World->GetMapName());
				return nullptr;
			}
			ViewportName = FString::Printf(TEXT("%s game viewport (%s)"), LexToString(World->WorldType), *World->GetMapName());
		}
		else
		{
#if WITH_EDITOR
			if (!GIsEditor || IsRunningCommandlet())
			{
				OutError = TEXT("EditorViewport recording needs an interactive editor session.");
				return nullptr;
			}
			FResolvedEditorViewport Resolved;
			if (!ResolveEditorViewport(Options.ViewportId, Resolved, OutError))
			{
				return nullptr;
			}
			EditorViewport = MoveTemp(Resolved.Widget);
			SceneViewport = MoveTemp(Resolved.SceneViewport);
			ViewportName = MoveTemp(Resolved.DisplayName);
#else
			OutError = TEXT("EditorViewport recording is only available in the editor.");
			return nullptr;
#endif
		}

		if (!FApp::CanEverRender() || !FSlateApplication::IsInitialized())
		{
			OutError = TEXT("Viewport recording needs a rendering Slate host, and this session renders nothing (for example under -nullrhi).");
			return nullptr;
		}
		const TSharedPtr<SViewport> ViewportWidget = SceneViewport->GetViewportWidget().Pin();
		if (!ViewportWidget || (!bCaptureRenderedFrames && !FSlateApplication::Get().FindWidgetWindow(ViewportWidget.ToSharedRef())))
		{
			OutError = FString::Printf(TEXT("The viewport %s is not shown in any window, so there is nothing to record. A viewport in a background tab must be brought to the front first; ListEditorViewports reports bIsVisible."),
				*ViewportName);
			return nullptr;
		}
		const FIntPoint ViewportSize = SceneViewport->GetSizeXY();
		TArray<FString> Warnings;
		OutOutputSize = ComputeRecordingOutputSize(ViewportSize, Options.MaxResolution, GetMaxResolutionCVar(), Warnings);
		if (OutOutputSize.X < 2 || OutOutputSize.Y < 2)
		{
			OutError = FString::Printf(TEXT("The viewport is %dx%d, which at MaxResolution %d gives a %dx%d output, too small to encode; recordings need at least 2x2 pixels."),
				ViewportSize.X, ViewportSize.Y, Options.MaxResolution, OutOutputSize.X, OutOutputSize.Y);
			return nullptr;
		}

		TUniquePtr<FViewportFrameSource> Source = MakeUnique<FViewportFrameSource>(
			SceneViewport.ToSharedRef(), ViewportWidget.ToSharedRef(), OutOutputSize, MoveTemp(ViewportName), MoveTemp(Warnings));
		if (World && GameViewportClient)
		{
			Source->SetGameViewport(*World, *GameViewportClient, bCaptureRenderedFrames);
		}
#if WITH_EDITOR
		if (EditorViewport)
		{
			Source->SetEditorViewport(EditorViewport.ToSharedRef());
		}
#endif
		return Source;
#endif // WITH_SCENECAPTURE_REALTIME_RECORDER
	}
}

#undef LOCTEXT_NAMESPACE
