// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SAudioToolkitVectorscopePanelWidget.h"

#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/UICommandInfo.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "InputCoreTypes.h"
#include "Layout/Clipping.h"
#include "Layout/WidgetPath.h"
#include "Styling/CoreStyle.h"
#include "Utils/AudioToolkitMenuEntryHelpers.h"
#include "Widgets/SAudioToolkitAxisGridWidget.h"
#include "Widgets/SAudioToolkitFillWidget.h"
#include "Widgets/SAudioToolkitVectorViewerWidget.h"
#include "Widgets/SOverlay.h"

#define LOCTEXT_NAMESPACE "AudioToolkitVectorscopePanelWidget"

namespace UE::Audio::WidgetToolkit
{
	namespace AudioToolkitVectorscopePanelWidgetPrivate
	{
		// Pushes the shared grid settings to one overlay, applying that overlay's fixed orientation.
		void ApplyGridSettingsToWidget(const TSharedPtr<SAudioToolkitAxisGridWidget>& InGridWidget, const FAudioToolkitAxisGridWidgetSettings& InSettings, const TEnumAsByte<EOrientation> InOrientation)
		{
			if (!InGridWidget.IsValid())
			{
				return;
			}

			FAudioToolkitAxisGridWidgetSettings GridSettings = InSettings;
			GridSettings.Orientation = InOrientation;

			InGridWidget->SetSettings(GridSettings);
		}
	}

	void SAudioToolkitVectorscopePanelWidget::Construct(const FArguments& InArgs)
	{
		bShowGrid = InArgs._ShowGrid;
		OnSettingsChanged = InArgs._OnSettingsChanged;

		// Only when someone listens, since a menu spin box that reports its edits takes no mouse wheel.
		const FSimpleDelegate OnChildMenuEditFinished = OnSettingsChanged.IsBound() ? FSimpleDelegate::CreateSP(this, &SAudioToolkitVectorscopePanelWidget::NotifySettingsChanged) : FSimpleDelegate();

		// Nothing can be subscribed yet, so any broadcast is a no-op; this just clamps the authored windows into place before any provider registers.
		ApplyViewWindows(InArgs._MaxPersistenceMs, InArgs._PersistenceMs);

		ChildSlot
		[
			SNew(SOverlay)

			// Background
			+ SOverlay::Slot()
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			[
				SAssignNew(BackgroundWidget, SAudioToolkitFillWidget)
				.Color(InArgs._BackgroundColor)
				.OnContextMenuEditFinished(OnChildMenuEditFinished)
			]

			// Trace viewer
			+ SOverlay::Slot()
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			[
				SAssignNew(VectorViewerWidget, SAudioToolkitVectorViewerWidget)
				.Clipping(EWidgetClipping::ClipToBounds)
				.OnContextMenuEditFinished(OnChildMenuEditFinished)
			]

			// X axis grid (vertical lines)
			+ SOverlay::Slot()
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			[
				SAssignNew(GridWidgetX, SAudioToolkitAxisGridWidget)
				.Orientation(TEnumAsByte<EOrientation>(Orient_Horizontal))
				.Visibility(this, &SAudioToolkitVectorscopePanelWidget::GetGridVisibility)
				.OnContextMenuEditFinished(OnChildMenuEditFinished)
			]

			// Y axis grid (horizontal lines)
			+ SOverlay::Slot()
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			[
				SAssignNew(GridWidgetY, SAudioToolkitAxisGridWidget)
				.Orientation(TEnumAsByte<EOrientation>(Orient_Vertical))
				.Visibility(this, &SAudioToolkitVectorscopePanelWidget::GetGridVisibility)
				// Follows the X grid, so context-menu style edits apply to both overlays.
				.GridColor(this, &SAudioToolkitVectorscopePanelWidget::GetFollowGridColor)
				.GridThickness(this, &SAudioToolkitVectorscopePanelWidget::GetFollowGridThickness)
			]
		];

		// The children otherwise reset to the values they were built with, unlike the panel's own entries.
		SetResetSettings(FAudioToolkitVectorscopePanelWidgetSettings());
	}

	void SAudioToolkitVectorscopePanelWidget::SetSettings(const FAudioToolkitVectorscopePanelWidgetSettings& InSettings)
	{
		Settings = InSettings;

		if (BackgroundWidget.IsValid())
		{
			BackgroundWidget->SetSettings(InSettings.BackgroundSettings);
		}

		if (VectorViewerWidget.IsValid())
		{
			VectorViewerWidget->SetSettings(InSettings.ViewerSettings);
		}

		// Broadcasts once on change, so an attached provider re-sizes its capture buffer to the authored windows.
		ApplyViewWindows(InSettings.MaxPersistenceMs, InSettings.PersistenceMs);

		if (!bShowGrid.IsBound())
		{
			bShowGrid = InSettings.bShowGrid;
		}

		AudioToolkitVectorscopePanelWidgetPrivate::ApplyGridSettingsToWidget(GridWidgetX, InSettings.GridSettings, Orient_Horizontal);
		AudioToolkitVectorscopePanelWidgetPrivate::ApplyGridSettingsToWidget(GridWidgetY, InSettings.GridSettings, Orient_Vertical);

		Invalidate(EInvalidateWidgetReason::Layout | EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitVectorscopePanelWidget::SetResetSettings(const FAudioToolkitVectorscopePanelWidgetSettings& InResetSettings)
	{
		ResetSettings = InResetSettings;

		if (BackgroundWidget.IsValid())
		{
			BackgroundWidget->SetResetSettings(InResetSettings.BackgroundSettings);
		}

		if (VectorViewerWidget.IsValid())
		{
			VectorViewerWidget->SetResetSettings(InResetSettings.ViewerSettings);
		}

		if (GridWidgetX.IsValid())
		{
			GridWidgetX->SetResetSettings(InResetSettings.GridSettings);
		}

		if (GridWidgetY.IsValid())
		{
			GridWidgetY->SetResetSettings(InResetSettings.GridSettings);
		}
	}

	FAudioToolkitVectorscopePanelWidgetSettings SAudioToolkitVectorscopePanelWidget::GetSettings() const
	{
		FAudioToolkitVectorscopePanelWidgetSettings CurrentSettings = Settings;
		CurrentSettings.bShowGrid = bShowGrid.Get();
		CurrentSettings.PersistenceMs = DesiredViewWindowMs;
		CurrentSettings.MaxPersistenceMs = MaxPersistenceMs;

		if (BackgroundWidget.IsValid())
		{
			CurrentSettings.BackgroundSettings.FillPainterSettings.Color = BackgroundWidget->GetColor();
		}

		if (VectorViewerWidget.IsValid())
		{
			CurrentSettings.ViewerSettings.LineColor = VectorViewerWidget->GetLineColor();
			CurrentSettings.ViewerSettings.LineThickness = VectorViewerWidget->GetLineThickness();
			CurrentSettings.ViewerSettings.ScaleFactor = VectorViewerWidget->GetScaleFactor();
		}

		// The Y grid follows the X grid's style.
		if (GridWidgetX.IsValid())
		{
			CurrentSettings.GridSettings.GridColor = GridWidgetX->GetGridColor();
			CurrentSettings.GridSettings.GridThickness = GridWidgetX->GetGridThickness();
		}

		return CurrentSettings;
	}

	EVisibility SAudioToolkitVectorscopePanelWidget::GetGridVisibility() const
	{
		return bShowGrid.Get() ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
	}

	FSlateColor SAudioToolkitVectorscopePanelWidget::GetFollowGridColor() const
	{
		return GridWidgetX.IsValid() ? GridWidgetX->GetGridColor() : AxisGridWidgetSettingsDefaults::GetDefaultGridColor();
	}

	float SAudioToolkitVectorscopePanelWidget::GetFollowGridThickness() const
	{
		return GridWidgetX.IsValid() ? GridWidgetX->GetGridThickness() : AxisGridWidgetSettingsDefaults::GridThickness;
	}

	void SAudioToolkitVectorscopePanelWidget::SetData(const FAudioToolkitFixedSampledSequenceView& InData)
	{
		if (VectorViewerWidget.IsValid())
		{
			VectorViewerWidget->SetData(InData);
		}
	}

	void SAudioToolkitVectorscopePanelWidget::Tick(const FGeometry& InAllottedGeometry, const double InCurrentTime, const float InDeltaTime)
	{
		SCompoundWidget::Tick(InAllottedGeometry, InCurrentTime, InDeltaTime);

		// No-op unless a provider registered this widget as Deferred.
		ReadLatestFromInbox();
	}

	SAudioToolkitVectorscopePanelWidget::FOnViewRequestChanged& SAudioToolkitVectorscopePanelWidget::OnViewRequestChanged()
	{
		return ViewRequestChangedDelegate;
	}

	FAudioToolkitViewRequest SAudioToolkitVectorscopePanelWidget::GetViewRequest() const
	{
		// The live providers' domain is milliseconds relative to now, so the persistence window trails from zero.
		FAudioToolkitViewRequest ViewRequest;
		ViewRequest.ViewRange = { -DesiredViewWindowMs, 0.0 };
		ViewRequest.MaxViewRange = { -MaxPersistenceMs, 0.0 };

		return ViewRequest;
	}

	void SAudioToolkitVectorscopePanelWidget::SetViewWindowMs(const float InDesiredMs)
	{
		ApplyViewWindows(MaxPersistenceMs, InDesiredMs);
	}

	void SAudioToolkitVectorscopePanelWidget::SetMaxPersistenceMs(const float InMaxMs)
	{
		// Re-clamps the current window against the new ceiling.
		ApplyViewWindows(InMaxMs, DesiredViewWindowMs);
	}

	void SAudioToolkitVectorscopePanelWidget::ApplyViewWindows(const float InMaxMs, const float InDesiredMs)
	{
		const float NewMaxPersistenceMs = FMath::Clamp(InMaxMs, VectorscopePanelWidgetSettingsDefaults::MinPersistenceMs, AbsoluteMaxPersistenceMs);
		const float NewDesiredViewWindowMs = FMath::Clamp(InDesiredMs, VectorscopePanelWidgetSettingsDefaults::MinPersistenceMs, NewMaxPersistenceMs);

		const bool bChanged = NewMaxPersistenceMs != MaxPersistenceMs || NewDesiredViewWindowMs != DesiredViewWindowMs;

		MaxPersistenceMs = NewMaxPersistenceMs;
		DesiredViewWindowMs = NewDesiredViewWindowMs;

		if (bChanged)
		{
			ViewRequestChangedDelegate.Broadcast(GetViewRequest());
		}
	}

	void SAudioToolkitVectorscopePanelWidget::SetAnimatedFill(bool bInAnimatedFill)
	{
		if (BackgroundWidget.IsValid())
		{
			BackgroundWidget->SetAnimatedFill(bInAnimatedFill);
		}
	}

	void SAudioToolkitVectorscopePanelWidget::SetProceduralFill(const TSharedPtr<IAudioToolkitProceduralFill>& InProceduralFill)
	{
		if (BackgroundWidget.IsValid())
		{
			BackgroundWidget->SetProceduralFill(InProceduralFill);
		}
	}

	FReply SAudioToolkitVectorscopePanelWidget::OnMouseButtonUp(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
	{
		if (InMouseEvent.GetEffectingButton() == EKeys::RightMouseButton)
		{
			const FWidgetPath WidgetPath = InMouseEvent.GetEventPath() ? *InMouseEvent.GetEventPath() : FWidgetPath();

			FSlateApplication::Get().PushMenu(
				AsShared(),
				WidgetPath,
				BuildContextMenu(),
				InMouseEvent.GetScreenSpacePosition(),
				FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu)
			);

			return FReply::Handled();
		}

		return FReply::Unhandled();
	}

	void SAudioToolkitVectorscopePanelWidget::HandlePersistenceChanged(const float InNewValue)
	{
		SetViewWindowMs(InNewValue);
	}

	void SAudioToolkitVectorscopePanelWidget::HandleShowGridChanged(const bool bInShowGrid)
	{
		bShowGrid = bInShowGrid;

		NotifySettingsChanged();
	}

	bool SAudioToolkitVectorscopePanelWidget::IsShowGridChecked() const
	{
		return bShowGrid.Get();
	}

	void SAudioToolkitVectorscopePanelWidget::NotifySettingsChanged() const
	{
		OnSettingsChanged.ExecuteIfBound(GetSettings());
	}

	TSharedRef<SWidget> SAudioToolkitVectorscopePanelWidget::BuildContextMenu()
	{
		using namespace MenuEntryHelpers;

		const bool bCloseWindowAfterMenuSelection = false;
		const bool bCloseSelfOnly = false;
		const bool bSearchable = false;

		FMenuBuilder MenuBuilder(bCloseWindowAfterMenuSelection, nullptr, nullptr, bCloseSelfOnly, &FCoreStyle::Get(), bSearchable);

		MenuBuilder.BeginSection("AnalyzerSettings", LOCTEXT("AnalyzerSettingsSection", "Analyzer Settings"));
		{
			// Persistence
			FAudioToolkitSpinBoxMenuEntryParams SpinBoxParams;
			SpinBoxParams.Label = LOCTEXT("PersistenceLabel", "Persistence (ms)");
			SpinBoxParams.MinValue = VectorscopePanelWidgetSettingsDefaults::MinPersistenceMs;
			SpinBoxParams.MaxValue = MaxPersistenceMs;
			SpinBoxParams.Delta = 1.0f;
			SpinBoxParams.FractionalDigits = 0;
			SpinBoxParams.Value = DesiredViewWindowMs;
			SpinBoxParams.OnValueChanged = SSpinBox<float>::FOnValueChanged::CreateSP(this, &SAudioToolkitVectorscopePanelWidget::HandlePersistenceChanged);
			SpinBoxParams.ResetValue = TOptional<float>(ResetSettings.PersistenceMs);

			// Only when someone listens, since a menu spin box that reports its edits takes no mouse wheel.
			if (OnSettingsChanged.IsBound())
			{
				SpinBoxParams.OnEditFinished = FSimpleDelegate::CreateSP(this, &SAudioToolkitVectorscopePanelWidget::NotifySettingsChanged);
			}

			AddSpinBoxMenuEntry(SpinBoxParams, MenuBuilder);
		}
		MenuBuilder.EndSection();

		// A section left without entries renders no heading; FMenuBuilder only applies it once a first entry is added.
		MenuBuilder.BeginSection("BackgroundStyle", LOCTEXT("BackgroundStyleSection", "Background Style"));
		{
			if (BackgroundWidget.IsValid())
			{
				BackgroundWidget->AddContextMenuEntries(MenuBuilder);
			}
		}
		MenuBuilder.EndSection();

		MenuBuilder.BeginSection("VectorscopeStyle", LOCTEXT("VectorscopeStyleSection", "Vectorscope Style"));
		{
			if (VectorViewerWidget.IsValid())
			{
				VectorViewerWidget->AddContextMenuEntries(MenuBuilder);
			}
		}
		MenuBuilder.EndSection();

		MenuBuilder.BeginSection("GridStyle", LOCTEXT("GridStyleSection", "Grid Style"));
		{
			if (GridWidgetX.IsValid())
			{
				GridWidgetX->AddContextMenuEntries(MenuBuilder);
			}

			// No-op while the Y grid's style attributes are bound to follow the X grid.
			if (GridWidgetY.IsValid())
			{
				GridWidgetY->AddContextMenuEntries(MenuBuilder);
			}

			// Show grid
			if (!bShowGrid.IsBound())
			{
				AddCheckBoxMenuEntry(
					FAudioToolkitCheckBoxMenuEntryParams{
						.Label            = LOCTEXT("ShowGridLabel", "Show Grid"),
						.ToolTip          = LOCTEXT("ShowGridTooltip", "Toggles the grid overlays."),
						.IsChecked        = TAttribute<bool>::CreateSP(this, &SAudioToolkitVectorscopePanelWidget::IsShowGridChecked),
						.OnCheckedChanged = TDelegate<void(bool)>::CreateSP(this, &SAudioToolkitVectorscopePanelWidget::HandleShowGridChanged),
						.ResetValue       = TOptional<bool>(ResetSettings.bShowGrid) },
					MenuBuilder);
			}
		}
		MenuBuilder.EndSection();

		return MenuBuilder.MakeWidget();
	}
}

#undef LOCTEXT_NAMESPACE
