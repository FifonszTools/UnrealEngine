// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "Interfaces/AudioThreadSafeDataRangeReceiver.h"
#include "Layout/Visibility.h"
#include "Misc/Attribute.h"
#include "Settings/AudioToolkitVectorscopePanelWidgetSettings.h"
#include "Styling/SlateColor.h"
#include "Widgets/SCompoundWidget.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

namespace UE::Audio::WidgetToolkit
{
	class SAudioToolkitAxisGridWidget;
	class IAudioToolkitProceduralFill;
	class SAudioToolkitFillWidget;
	class SAudioToolkitVectorViewerWidget;

	// Fired with the edited settings once an edit made in the context menu is done, so the owner can save them.
	DECLARE_DELEGATE_OneParam(FOnAudioToolkitVectorscopeSettingsChanged, const FAudioToolkitVectorscopePanelWidgetSettings& /*InSettings*/);

	/**
	 * Composes an X/Y trace viewer with two grid overlays (horizontal + vertical). Data pushed to the panel is forwarded to the viewer.
	 */
	class SAudioToolkitVectorscopePanelWidget : public SCompoundWidget, public TAudioThreadSafeDataRangeReceiver<FAudioToolkitFixedSampledSequenceView>
	{
	public:
		SLATE_BEGIN_ARGS(SAudioToolkitVectorscopePanelWidget)
			: _BackgroundColor(FillPainterSettingsDefaults::GetDefaultFillColor())
			, _ShowGrid(VectorscopePanelWidgetSettingsDefaults::bShowGrid)
			, _PersistenceMs(VectorscopePanelWidgetSettingsDefaults::PersistenceMs)
			, _MaxPersistenceMs(VectorscopePanelWidgetSettingsDefaults::MaxPersistenceMs)
		{}
			// Style
			SLATE_ATTRIBUTE(FLinearColor, BackgroundColor)
			SLATE_ATTRIBUTE(bool, ShowGrid)

			// Behavior
			SLATE_ARGUMENT(float, PersistenceMs)
			SLATE_ARGUMENT(float, MaxPersistenceMs)

			// Fired with the edited settings once an edit made in the context menu is done: a toggle, a committed number,
			// or a closed color picker.
			SLATE_EVENT(FOnAudioToolkitVectorscopeSettingsChanged, OnSettingsChanged)
		SLATE_END_ARGS()

		UE_API void Construct(const FArguments& InArgs);

		// Pushes the aggregate settings, forwarding each part to the child widgets.
		UE_API void SetSettings(const FAudioToolkitVectorscopePanelWidgetSettings& InSettings);

		// The settings the context menu's reset buttons restore, forwarded to the child widgets; the struct defaults until set.
		UE_API void SetResetSettings(const FAudioToolkitVectorscopePanelWidgetSettings& InResetSettings);

		// The settings last pushed, with the user's edits from the context menu read back from the child widgets.
		UE_API FAudioToolkitVectorscopePanelWidgetSettings GetSettings() const;

		// IAudioDataReceiver interface overrides
		UE_API virtual void SetData(const FAudioToolkitFixedSampledSequenceView& InData) override;

		// IAudioDataRangeReceiver interface overrides
		UE_API virtual FOnViewRequestChanged& OnViewRequestChanged() override;

		// The current view request, for passing to a provider at registration.
		UE_API FAudioToolkitViewRequest GetViewRequest() const;

		// SWidget interface overrides
		UE_API virtual FReply OnMouseButtonUp(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
		UE_API virtual void Tick(const FGeometry& InAllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

		// Sets the authored persistence (view window), clamped to MaxPersistenceMs. Broadcasts on change so an attached provider re-sizes.
		UE_API void SetViewWindowMs(const float InDesiredMs);

		// Sets the maximum persistence, clamped to AbsoluteMaxPersistenceMs. Re-clamps the current window and broadcasts on change.
		UE_API void SetMaxPersistenceMs(const float InMaxMs);

		// Marks the background brush fill as animated, forwarded to the background widget.
		UE_API void SetAnimatedFill(bool bInAnimatedFill);

		// Injects procedural background content, forwarded to the background widget.
		UE_API void SetProceduralFill(const TSharedPtr<IAudioToolkitProceduralFill>& InProceduralFill);

	private:
		// Builds the right-click context menu exposing the persistence and style controls.
		TSharedRef<SWidget> BuildContextMenu();

		// Clamps and stores both persistence windows, broadcasting once when either changed.
		void ApplyViewWindows(const float InMaxMs, const float InDesiredMs);

		// Visibility both grid overlays bind to, driven by bShowGrid.
		EVisibility GetGridVisibility() const;

		// Y-grid style attributes bind to these, following the X grid.
		FSlateColor GetFollowGridColor() const;
		float GetFollowGridThickness() const;

		// Context-menu persistence spin-box handler.
		void HandlePersistenceChanged(const float InNewValue);

		// Context-menu grid toggle.
		void HandleShowGridChanged(const bool bInShowGrid);
		bool IsShowGridChecked() const;

		// Tells the owner a context menu edit is done.
		void NotifySettingsChanged() const;

		TSharedPtr<SAudioToolkitFillWidget> BackgroundWidget;
		TSharedPtr<SAudioToolkitVectorViewerWidget> VectorViewerWidget;
		TSharedPtr<SAudioToolkitAxisGridWidget> GridWidgetX;
		TSharedPtr<SAudioToolkitAxisGridWidget> GridWidgetY;

		// The settings last pushed; the context menu edits live in the child widgets and the members below.
		FAudioToolkitVectorscopePanelWidgetSettings Settings;

		FAudioToolkitVectorscopePanelWidgetSettings ResetSettings;

		// Hard ceiling on the authored maximum persistence; bounds worst-case capture memory.
		static constexpr float AbsoluteMaxPersistenceMs = VectorscopePanelWidgetSettingsDefaults::MaxPersistenceMs;

		// Authored maximum persistence (view window) in milliseconds; sizes the provider's capture buffer to at least this window.
		float MaxPersistenceMs = VectorscopePanelWidgetSettingsDefaults::MaxPersistenceMs;

		// Live view-window state driving the provider (persistence) and the menu spin boxes.
		float DesiredViewWindowMs = VectorscopePanelWidgetSettingsDefaults::PersistenceMs;

		// When caller-bound, SetSettings leaves it alone and the context-menu toggle is hidden.
		TAttribute<bool> bShowGrid = VectorscopePanelWidgetSettingsDefaults::bShowGrid;

		FOnViewRequestChanged ViewRequestChangedDelegate;
		FOnAudioToolkitVectorscopeSettingsChanged OnSettingsChanged;
	};
}

#undef UE_API
