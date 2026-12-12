// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RealtimeRecorderEditorSubsystem.h"

#include "Editor.h"
#include "EditorViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "HAL/PlatformTime.h"
#include "ILevelEditor.h"
#include "Layout/Children.h"
#include "Layout/WidgetPath.h"
#include "LevelEditor.h"
#include "LevelEditorViewport.h"
#include "LevelViewportType.h"
#include "Math/Vector2D.h"
#include "Modules/ModuleManager.h"
#include "RealtimeRecorderSubsystem.h"
#include "RecorderVideoProducer.h"
#include "SEditorViewport.h"
#include "SLevelViewport.h"
#include "Slate/SceneViewport.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/NameTypes.h"
#include "ViewportToolbar/UnrealEdViewportToolbar.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(RealtimeRecorderEditorSubsystem)

namespace UE::RealtimeRecorder::Private
{
	namespace
	{
		TArray<TSharedPtr<SLevelViewport>> GetLevelViewports()
		{
			// Not GetModuleChecked: an editor binary run with -game has no level editor loaded.
			FLevelEditorModule* const LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>("LevelEditor");
			const TSharedPtr<ILevelEditor> LevelEditor = LevelEditorModule ? LevelEditorModule->GetFirstLevelEditor() : nullptr;
			return LevelEditor ? LevelEditor->GetViewports() : TArray<TSharedPtr<SLevelViewport>>();
		}

		/** SEditorViewport::IsVisible's threshold, which the engine keeps as a local constant. */
		constexpr double ViewportTickRecencySeconds = 0.25;

		/** Widget as one of LevelViewports, found by identity rather than by cast; null for any other viewport. */
		const SLevelViewport* FindLevelViewport(const SEditorViewport& Widget, const TArray<TSharedPtr<SLevelViewport>>& LevelViewports)
		{
			const TSharedPtr<SLevelViewport>* const Found = LevelViewports.FindByPredicate([&Widget](const TSharedPtr<SLevelViewport>& LevelViewport)
			{
				return static_cast<const SEditorViewport*>(LevelViewport.Get()) == &Widget;
			});
			return Found ? Found->Get() : nullptr;
		}

		/**
		 * SEditorViewport::IsVisible is true when Slate ticked the widget in the last 0.25 s of wall time, which it does
		 * only while painting it, and also before its first paint; a zero size rules that case out. Once Slate's own last
		 * tick began more than 0.25 s ago it is false for every viewport, which is the normal state of a backgrounded,
		 * throttled editor; then only the size and window checks, plus a level viewport's foreground tab, still tell.
		 */
		bool IsViewportShown(const TSharedRef<SEditorViewport>& Widget, const TArray<TSharedPtr<SLevelViewport>>& LevelViewports)
		{
			const FVector2D LocalSize(Widget->GetTickSpaceGeometry().GetLocalSize());
			if (LocalSize.X <= 0.0 || LocalSize.Y <= 0.0 || !FSlateApplication::IsInitialized())
			{
				return false;
			}
			if (!Widget->IsVisible())
			{
				if (FPlatformTime::Seconds() - FSlateApplication::Get().GetCurrentTime() <= ViewportTickRecencySeconds)
				{
					return false;
				}
				const SLevelViewport* const LevelViewport = FindLevelViewport(*Widget, LevelViewports);
				if (LevelViewport && !LevelViewport->IsInForegroundTab())
				{
					return false;
				}
			}
			const TSharedPtr<SWindow> Window = FSlateApplication::Get().FindWidgetWindow(Widget);
			return Window && Window->IsVisible() && !Window->IsWindowMinimized();
		}

		/** The viewport used with no ViewportId: the active level viewport. It may be hidden. */
		TSharedPtr<SEditorViewport> GetDefaultViewport()
		{
			if (GCurrentLevelEditingViewportClient)
			{
				if (const TSharedPtr<SEditorViewport> Widget = GCurrentLevelEditingViewportClient->GetEditorViewportWidget())
				{
					return Widget;
				}
			}
			FLevelEditorModule* const LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>("LevelEditor");
			return LevelEditorModule ? LevelEditorModule->GetFirstActiveLevelViewport() : nullptr;
		}

		/** Hidden layout panes, such as the unused three of a maximized quad layout, have no size or no window. */
		bool IsLevelViewportListable(SLevelViewport& LevelViewport)
		{
			const TSharedPtr<FSceneViewport> SceneViewport = LevelViewport.GetSharedActiveViewport();
			const FIntPoint Size = SceneViewport ? SceneViewport->GetSizeXY() : FIntPoint::ZeroValue;
			return Size.X > 0 && Size.Y > 0 && FSlateApplication::IsInitialized()
				&& FSlateApplication::Get().FindWidgetWindow(LevelViewport.AsShared()).IsValid();
		}

		/** "Level Viewport (Perspective)", by the view the user sees, numbered when listable viewports share a view. */
		FString GetLevelViewportName(const SLevelViewport& Target, const TArray<TSharedPtr<SLevelViewport>>& LevelViewports)
		{
			const TSharedPtr<FEditorViewportClient> TargetClient = Target.GetViewportClient();
			const ELevelViewportType TargetType = TargetClient ? TargetClient->GetViewportType() : LVT_Perspective;
			int32 Ordinal = 0;
			int32 SameTypeCount = 0;
			for (const TSharedPtr<SLevelViewport>& LevelViewport : LevelViewports)
			{
				const TSharedPtr<FEditorViewportClient> Client = LevelViewport ? LevelViewport->GetViewportClient() : nullptr;
				if (!Client || Client->GetViewportType() != TargetType || (LevelViewport.Get() != &Target && !IsLevelViewportListable(*LevelViewport)))
				{
					continue;
				}
				++SameTypeCount;
				if (LevelViewport.Get() == &Target)
				{
					Ordinal = SameTypeCount;
				}
			}
			const FString Label = UE::UnrealEd::GetCameraSubmenuLabelFromViewportType(TargetType).ToString();
			return SameTypeCount > 1 ? FString::Printf(TEXT("Level Viewport (%s %d)"), *Label, Ordinal) : FString::Printf(TEXT("Level Viewport (%s)"), *Label);
		}

		/**
		 * The tab showing Widget. A tab's content is not its child: it sits in the enclosing SDockingTabStack, which shows
		 * only its foreground tab's content, so the stack's foreground tab is the one.
		 */
		TSharedPtr<SDockTab> FindHostTab(const TSharedRef<SWidget>& Widget)
		{
			static const FName DockingTabStackType("SDockingTabStack");
			static const FName DockTabType("SDockTab");
			TSharedPtr<SWidget> Stack = Widget->GetParentWidget();
			while (Stack && Stack->GetType() != DockingTabStackType)
			{
				Stack = Stack->GetParentWidget();
			}
			if (!Stack)
			{
				return nullptr;
			}
			TArray<TSharedRef<SWidget>> Pending = { Stack.ToSharedRef() };
			for (int32 Index = 0; Index < Pending.Num(); ++Index)
			{
				const TSharedRef<SWidget> Current = Pending[Index];
				if (Current->GetType() == DockTabType)
				{
					const TSharedRef<SDockTab> Tab = StaticCastSharedRef<SDockTab>(Current);
					if (Tab->IsForeground())
					{
						return Tab;
					}
					continue;
				}
				if (Current == Widget)
				{
					continue;
				}
				FChildren* const Children = Current->GetChildren();
				for (int32 ChildIndex = 0; Children && ChildIndex < Children->Num(); ++ChildIndex)
				{
					Pending.Add(Children->GetChildAt(ChildIndex));
				}
			}
			return nullptr;
		}

		/** The asset whose editor spawned the tab showing Widget. Unknown while the tab is in the background. */
		void DescribeAssetEditorViewport(const TSharedRef<SEditorViewport>& Widget, FString& OutDisplayName, FString& OutAssetPath)
		{
			const TSharedPtr<SDockTab> Tab = FindHostTab(Widget);
			const TSharedPtr<FTabManager> TabManager = Tab ? Tab->GetTabManagerPtr() : nullptr;
			UAssetEditorSubsystem* const AssetEditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
			if (TabManager && AssetEditorSubsystem)
			{
				for (UObject* const Asset : AssetEditorSubsystem->GetAllEditedAssets())
				{
					for (IAssetEditorInstance* const Editor : AssetEditorSubsystem->FindEditorsForAsset(Asset))
					{
						if (Asset && Editor && Editor->GetAssociatedTabManager() == TabManager)
						{
							OutAssetPath = Asset->GetPathName();
							OutDisplayName = FString::Printf(TEXT("%s (%s)"), *Asset->GetName(), *FName::NameToDisplayString(Editor->GetEditorName().ToString(), false));
							return;
						}
					}
				}
			}
			OutDisplayName = Tab ? FString::Printf(TEXT("%s (asset editor)"), *Tab->GetTabLabel().ToString()) : FString(TEXT("Asset editor viewport"));
		}

		/** False when Widget presents no scene viewport. */
		bool DescribeViewport(const TSharedRef<SEditorViewport>& Widget, const TArray<TSharedPtr<SLevelViewport>>& LevelViewports,
			FRealtimeRecorderResolvedEditorViewport& OutDescription)
		{
			const int32 LevelIndex = LevelViewports.IndexOfByPredicate([&Widget](const TSharedPtr<SLevelViewport>& LevelViewport)
			{
				return static_cast<const SEditorViewport*>(LevelViewport.Get()) == &Widget.Get();
			});
			if (LevelIndex != INDEX_NONE)
			{
				OutDescription.Kind = ERealtimeRecorderViewportKind::LevelEditor;
				// The active viewport, which is the game's while PIE plays inside this level viewport.
				OutDescription.SceneViewport = LevelViewports[LevelIndex]->GetSharedActiveViewport();
				OutDescription.DisplayName = GetLevelViewportName(*LevelViewports[LevelIndex], LevelViewports);
			}
			else
			{
				OutDescription.Kind = ERealtimeRecorderViewportKind::AssetEditor;
				OutDescription.SceneViewport = Widget->GetSceneViewport();
				DescribeAssetEditorViewport(Widget, OutDescription.DisplayName, OutDescription.AssetPath);
			}
			return OutDescription.SceneViewport.IsValid();
		}
	}
}

void URealtimeRecorderEditorSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	if (FSlateApplication::IsInitialized())
	{
		FocusChangingHandle = FSlateApplication::Get().OnFocusChanging().AddUObject(this, &URealtimeRecorderEditorSubsystem::HandleFocusChanging);
	}
	if (URealtimeRecorderSubsystem* const Recorder = GEngine ? GEngine->GetEngineSubsystem<URealtimeRecorderSubsystem>() : nullptr)
	{
		Recorder->SetEditorViewportResolver(
			[WeakThis = TWeakObjectPtr<URealtimeRecorderEditorSubsystem>(this)](const FGuid& ViewportId, FString& OutError) -> TSharedPtr<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe>
			{
				URealtimeRecorderEditorSubsystem* const This = WeakThis.Get();
				if (This == nullptr)
				{
					OutError = TEXT("The editor is shutting down.");
					return nullptr;
				}
				return This->MakeViewportProducer(ViewportId, OutError);
			});
	}
}

void URealtimeRecorderEditorSubsystem::Deinitialize()
{
	if (URealtimeRecorderSubsystem* const Recorder = GEngine ? GEngine->GetEngineSubsystem<URealtimeRecorderSubsystem>() : nullptr)
	{
		Recorder->SetEditorViewportResolver(nullptr);
	}
	if (FocusChangingHandle.IsValid() && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().OnFocusChanging().Remove(FocusChangingHandle);
	}
	FocusChangingHandle.Reset();
	LastInteractedViewport.Reset();
	ViewportIds.Reset();
	Super::Deinitialize();
}

void URealtimeRecorderEditorSubsystem::HandleFocusChanging(const FFocusEvent& FocusEvent, const FWeakWidgetPath& OldWidgetPath,
	const TSharedPtr<SWidget>& OldFocusedWidget, const FWidgetPath& NewWidgetPath, const TSharedPtr<SWidget>& NewFocusedWidget)
{
	// Clicking or tabbing into a viewport focuses its SViewport, so the focus path then contains its SEditorViewport;
	// the engine itself records this only for level viewports.
	if (!GEditor || !NewFocusedWidget)
	{
		return;
	}
	for (const FEditorViewportClient* const Client : GEditor->GetAllViewportClients())
	{
		const TSharedPtr<SEditorViewport> Widget = Client ? Client->GetEditorViewportWidget() : nullptr;
		if (Widget && NewWidgetPath.ContainsWidget(Widget.Get()))
		{
			LastInteractedViewport = Widget;
			return;
		}
	}
}

TArray<FRealtimeRecorderEditorViewport> URealtimeRecorderEditorSubsystem::ListEditorViewports()
{
	using namespace UE::RealtimeRecorder::Private;
	check(IsInGameThread());
	TArray<FRealtimeRecorderEditorViewport> Viewports;
	if (!GEditor)
	{
		return Viewports;
	}
	const TArray<TSharedPtr<SLevelViewport>> LevelViewports = GetLevelViewports();
	TSharedPtr<SEditorViewport> LastInteracted = LastInteractedViewport.Pin();
	if (!LastInteracted || !IsViewportShown(LastInteracted.ToSharedRef(), LevelViewports))
	{
		LastInteracted = GetDefaultViewport();
	}
	for (const FEditorViewportClient* const Client : GEditor->GetAllViewportClients())
	{
		const TSharedPtr<SEditorViewport> Widget = Client ? Client->GetEditorViewportWidget() : nullptr;
		FRealtimeRecorderResolvedEditorViewport Description;
		if (!Widget || !DescribeViewport(Widget.ToSharedRef(), LevelViewports, Description))
		{
			continue;
		}
		// Background-tab asset editors stay listed with bIsVisible false, so a caller can ask the user to show them.
		if (Description.Kind == ERealtimeRecorderViewportKind::LevelEditor && !IsLevelViewportListable(*StaticCastSharedPtr<SLevelViewport>(Widget)))
		{
			continue;
		}
		FRealtimeRecorderEditorViewport& Viewport = Viewports.AddDefaulted_GetRef();
		Viewport.ViewportId = ViewportIds.FindOrAdd(Widget.ToSharedRef());
		Viewport.Kind = Description.Kind;
		Viewport.DisplayName = MoveTemp(Description.DisplayName);
		Viewport.AssetPath = MoveTemp(Description.AssetPath);
		Viewport.Size = Description.SceneViewport->GetSizeXY();
		Viewport.bIsLastInteracted = Widget == LastInteracted;
		Viewport.bIsVisible = IsViewportShown(Widget.ToSharedRef(), LevelViewports);
	}
	return Viewports;
}

bool URealtimeRecorderEditorSubsystem::ResolveEditorViewport(const FGuid& ViewportId, FRealtimeRecorderResolvedEditorViewport& OutViewport, FString& OutError)
{
	using namespace UE::RealtimeRecorder::Private;
	check(IsInGameThread());
	OutViewport = FRealtimeRecorderResolvedEditorViewport();
	const TArray<TSharedPtr<SLevelViewport>> LevelViewports = GetLevelViewports();
	TSharedPtr<SEditorViewport> Widget;
	if (ViewportId.IsValid())
	{
		Widget = ViewportIds.Find(ViewportId);
		if (!Widget)
		{
			OutError = FString::Printf(TEXT("No open editor viewport has the ViewportId '%s'; it may have been closed, or be from an earlier editor session. Call ListEditorViewports for the current ids."),
				*ViewportId.ToString(EGuidFormats::DigitsWithHyphens));
			return false;
		}
	}
	else
	{
		Widget = GetDefaultViewport();
		if (!Widget)
		{
			OutError = TEXT("Found no editor viewport: no level editor viewport is active. Pass a ViewportId from ListEditorViewports.");
			return false;
		}
	}
	if (!DescribeViewport(Widget.ToSharedRef(), LevelViewports, OutViewport))
	{
		OutError = FString::Printf(TEXT("The editor viewport %s has no scene to capture."), *OutViewport.DisplayName);
		return false;
	}
	OutViewport.Widget = MoveTemp(Widget);
	OutViewport.bIsShown = IsViewportShown(OutViewport.Widget.ToSharedRef(), LevelViewports);
	return true;
}

TSharedPtr<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe> URealtimeRecorderEditorSubsystem::MakeViewportProducer(const FGuid& ViewportId, FString& OutError)
{
	FRealtimeRecorderResolvedEditorViewport Resolved;
	if (!ResolveEditorViewport(ViewportId, Resolved, OutError))
	{
		return nullptr;
	}
	const TSharedPtr<SViewport> ViewportWidget = Resolved.SceneViewport->GetViewportWidget().Pin();
	if (!ViewportWidget.IsValid())
	{
		OutError = FString::Printf(TEXT("The editor viewport %s has no viewport widget."), *Resolved.DisplayName);
		return nullptr;
	}
	return UE::RealtimeRecorder::MakeSlateViewportProducer(ViewportWidget.ToSharedRef(), Resolved.DisplayName);
}

TSharedPtr<SEditorViewport> URealtimeRecorderEditorSubsystem::FindEditorViewport(const FGuid& ViewportId)
{
	return ViewportIds.Find(ViewportId);
}
