// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SAudioToolkitOscilloscopePanelWidget.h"

#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "InputCoreTypes.h"
#include "Layout/Clipping.h"
#include "Styling/CoreStyle.h"
#include "Utils/AudioToolkitMenuEntryHelpers.h"
#include "Utils/AudioToolkitValueMapper.h"
#include "Utils/AudioToolkitWaveformUtils.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/SAudioToolkitAxisGridWidget.h"
#include "Widgets/SAudioToolkitFillWidget.h"
#include "Widgets/SAudioToolkitRulerWidget.h"
#include "Widgets/SAudioToolkitWaveformViewerWidget.h"
#include "Widgets/SOverlay.h"

#define LOCTEXT_NAMESPACE "AudioToolkitOscilloscopePanelWidget"

namespace UE::Audio::WidgetToolkit
{
	namespace AudioToolkitOscilloscopePanelWidgetPrivate
	{
		// The capture holds twice the maximum time window, so the trigger search has samples before the displayed ones.
		constexpr double TriggerWindowMultiplier = 2.0;

		// Rate a Samples axis assumes while there is no data, the common mixer rate, so the ruler is never empty.
		constexpr uint32 FallbackSampleRate = 48000;

		uint32 GetTimeRulerSampleRate(const uint32 InDataSampleRate)
		{
			return InDataSampleRate > 0 ? InDataSampleRate : FallbackSampleRate;
		}

		// A fixed ruler step is in the authored time unit, so the time ruler steps automatically in any other unit.
		FAudioToolkitRulerSettings GetTimeRulerSettingsForUnit(const FAudioToolkitRulerSettings& InSettings, const EAudioToolkitWaveformTimeUnit InUnit, const EAudioToolkitWaveformTimeUnit InAuthoredUnit)
		{
			FAudioToolkitRulerSettings Settings = InSettings;

			if (InUnit != InAuthoredUnit)
			{
				Settings.Step = RulerSettingsDefaults::Step;
			}

			return Settings;
		}

		// Pushes the shared grid settings to one overlay, applying that overlay's fixed orientation and minor divisions.
		void ApplyGridSettingsToWidget(const TSharedPtr<SAudioToolkitAxisGridWidget>& InGridWidget, const FAudioToolkitAxisGridWidgetSettings& InSettings, const TEnumAsByte<EOrientation> InOrientation, const int32 InNumMinorDivisions)
		{
			if (!InGridWidget.IsValid())
			{
				return;
			}

			FAudioToolkitAxisGridWidgetSettings GridSettings = InSettings;
			GridSettings.Orientation = InOrientation;
			GridSettings.NumMinorDivisions = InNumMinorDivisions;

			InGridWidget->SetSettings(GridSettings);
		}

		// A band behind a ruler, filled with a bound color.
		TSharedRef<SWidget> MakeRulerBand(const TSharedRef<SWidget>& InRuler, const TAttribute<FSlateColor>& InColor)
		{
			return SNew(SBorder)
				.BorderImage(FCoreStyle::Get().GetBrush("GenericWhiteBox"))
				.BorderBackgroundColor(InColor)
				.Padding(0.0f)
				[
					InRuler
				];
		}

		FAudioToolkitValueMapper MakeLinearMapper(const float InStart, const float InEnd)
		{
			const FAudioToolkitValueRange Range{ .Start = InStart, .End = InEnd };

			FAudioToolkitValueMapper Mapper;
			Mapper.Configure(EAudioToolkitValueMapping::Linear, Range, 0.0f);

			return Mapper;
		}
	}

	void SAudioToolkitOscilloscopePanelWidget::Construct(const FArguments& InArgs)
	{
		using namespace AudioToolkitOscilloscopePanelWidgetPrivate;

		bShowGrid = InArgs._ShowGrid;
		Channel = FMath::Max(InArgs._Channel, 1);
		TriggerMode = InArgs._TriggerMode;
		TriggerThreshold = FMath::Clamp(InArgs._TriggerThreshold, -1.0f, 1.0f);
		ContextMenuLayout = InArgs._ContextMenuLayout;

		AuthoredSettings.bShowGrid = bShowGrid.Get();
		AuthoredSettings.TimeWindowMs = InArgs._TimeWindowMs;
		AuthoredSettings.MaxTimeWindowMs = InArgs._MaxTimeWindowMs;
		AuthoredSettings.Channel = Channel;
		AuthoredSettings.TriggerMode = TriggerMode;
		AuthoredSettings.TriggerThreshold = TriggerThreshold;
		AuthoredSettings.ContextMenuLayout = ContextMenuLayout;

		AmplitudeRulerWidget = SNew(SAudioToolkitRulerWidget)
			.Orientation(TEnumAsByte<EOrientation>(Orient_Vertical));
		AmplitudeRulerWidget->SetMapper(MakeLinearMapper(-1.0f, 1.0f));

		TimeRulerWidget = SNew(SAudioToolkitRulerWidget)
			.Orientation(TEnumAsByte<EOrientation>(Orient_Horizontal));

		AmplitudeRulerBand = MakeRulerBand(AmplitudeRulerWidget.ToSharedRef(), MakeAttributeSP(this, &SAudioToolkitOscilloscopePanelWidget::GetAmplitudeRulerBackgroundColor));
		TimeRulerBand = MakeRulerBand(TimeRulerWidget.ToSharedRef(), MakeAttributeSP(this, &SAudioToolkitOscilloscopePanelWidget::GetTimeRulerBackgroundColor));

		// Plot: the waveform with the time and amplitude grids
		PlotWidget = SNew(SOverlay)

			// Waveform viewer
			+ SOverlay::Slot()
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			[
				SAssignNew(WaveformViewerWidget, SAudioToolkitWaveformViewerWidget)
				.Clipping(EWidgetClipping::ClipToBounds)
				.Channel(Channel)
				.TriggerMode(TriggerMode)
				.TriggerThreshold(TriggerThreshold)
			]

			// Time grid (vertical lines)
			+ SOverlay::Slot()
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			[
				SAssignNew(GridWidgetTime, SAudioToolkitAxisGridWidget)
				.Orientation(TEnumAsByte<EOrientation>(Orient_Horizontal))
				.Visibility(this, &SAudioToolkitOscilloscopePanelWidget::GetGridVisibility)
			]

			// Amplitude grid (horizontal lines)
			+ SOverlay::Slot()
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			[
				SAssignNew(GridWidgetAmplitude, SAudioToolkitAxisGridWidget)
				.Orientation(TEnumAsByte<EOrientation>(Orient_Vertical))
				.Visibility(this, &SAudioToolkitOscilloscopePanelWidget::GetGridVisibility)
				// Follows the time grid, so context-menu style edits apply to both overlays.
				.GridColor(this, &SAudioToolkitOscilloscopePanelWidget::GetFollowGridColor)
				.GridThickness(this, &SAudioToolkitOscilloscopePanelWidget::GetFollowGridThickness)
			];

		ChildSlot
		[
			// Background and plot
			SNew(SOverlay)

			// Background, behind the plot and the rulers
			+ SOverlay::Slot()
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			[
				SAssignNew(BackgroundWidget, SAudioToolkitFillWidget)
				.Color(InArgs._BackgroundColor)
			]

			// Plot in the middle cell; the rulers take the cells beside it that their sides name.
			+ SOverlay::Slot()
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			.Padding(MakeAttributeSP(this, &SAudioToolkitOscilloscopePanelWidget::GetContentPadding))
			[
				SAssignNew(LayoutGrid, SGridPanel)
				.FillColumn(1, 1.0f)
				.FillRow(1, 1.0f)
			]
		];

		ApplyRulerSettings(AmplitudeRulerSettings, TimeRulerSettings);
		ApplyGridSettings();

		// Nothing can be subscribed yet, so any broadcast is a no-op.
		// This clamps the authored windows into place and pushes the window to the viewer and the time ruler before any provider registers.
		ApplyTimeWindows(InArgs._MaxTimeWindowMs, InArgs._TimeWindowMs);
		WaveformViewerWidget->SetTimeWindowMs(DesiredTimeWindowMs);
		UpdateTimeRuler();
	}

	void SAudioToolkitOscilloscopePanelWidget::SetSettings(const FAudioToolkitOscilloscopePanelWidgetSettings& InSettings)
	{
		using namespace AudioToolkitOscilloscopePanelWidgetPrivate;

		AuthoredSettings = InSettings;
		ContextMenuLayout = InSettings.ContextMenuLayout;

		if (BackgroundWidget.IsValid())
		{
			BackgroundWidget->SetSettings(InSettings.BackgroundSettings);
		}

		if (WaveformViewerWidget.IsValid())
		{
			WaveformViewerWidget->SetSettings(InSettings.ViewerSettings);
		}

		ApplyRulerSettings(InSettings.AmplitudeRulerSettings, InSettings.TimeRulerSettings);
		SetAmplitudeUnit(InSettings.AmplitudeUnit);

		// Each broadcasts once on change, so an attached provider re-sizes its capture buffer.
		ApplyTimeWindows(InSettings.MaxTimeWindowMs, InSettings.TimeWindowMs);
		SetTriggerMode(InSettings.TriggerMode);

		SetTimeUnit(InSettings.TimeUnit);
		SetChannel(InSettings.Channel);
		SetTriggerThreshold(InSettings.TriggerThreshold);

		if (!bShowGrid.IsBound())
		{
			bShowGrid = InSettings.bShowGrid;
		}

		AmplitudeRulerBackgroundColor = InSettings.AmplitudeRulerBackgroundColor;
		TimeRulerBackgroundColor = InSettings.TimeRulerBackgroundColor;

		GridSettings = InSettings.GridSettings;
		bGridFollowsRulers = InSettings.bGridFollowsRulers;
		TimeGridMinorDivisions = InSettings.TimeGridMinorDivisions;
		AmplitudeGridMinorDivisions = InSettings.AmplitudeGridMinorDivisions;

		ApplyGridSettings();

		Invalidate(EInvalidateWidgetReason::Layout | EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitOscilloscopePanelWidget::ApplyGridSettings()
	{
		using namespace AudioToolkitOscilloscopePanelWidgetPrivate;

		ApplyGridSettingsToWidget(GridWidgetTime, GridSettings, Orient_Horizontal, TimeGridMinorDivisions);
		ApplyGridSettingsToWidget(GridWidgetAmplitude, GridSettings, Orient_Vertical, AmplitudeGridMinorDivisions);

		ApplyGridLineSources();
	}

	void SAudioToolkitOscilloscopePanelWidget::ApplyGridLineSources()
	{
		if (!GridWidgetTime.IsValid() || !GridWidgetAmplitude.IsValid())
		{
			return;
		}

		if (!bGridFollowsRulers)
		{
			GridWidgetTime->SetLineSource(FAudioToolkitGridLineSource());
			GridWidgetAmplitude->SetLineSource(FAudioToolkitGridLineSource());
			return;
		}

		// Each grid spans its ruler's travel length, so the ruler's hash fractions place the lines on its hashes.
		const TWeakPtr<SAudioToolkitRulerWidget> TimeRulerWeak = TimeRulerWidget;
		const TWeakPtr<SAudioToolkitRulerWidget> AmplitudeRulerWeak = AmplitudeRulerWidget;

		GridWidgetTime->SetLineSource([TimeRulerWeak](float InLength, TArray<float>& OutRatios)
		{
			if (const TSharedPtr<SAudioToolkitRulerWidget> Ruler = TimeRulerWeak.Pin())
			{
				Ruler->GetHashTravelFractions(InLength, OutRatios);
			}
		});

		GridWidgetAmplitude->SetLineSource([AmplitudeRulerWeak](float InLength, TArray<float>& OutRatios)
		{
			if (const TSharedPtr<SAudioToolkitRulerWidget> Ruler = AmplitudeRulerWeak.Pin())
			{
				Ruler->GetHashTravelFractions(InLength, OutRatios);

				// The vertical ruler travels bottom to top; the grid measures from the top.
				for (float& Ratio : OutRatios)
				{
					Ratio = 1.0f - Ratio;
				}
			}
		});
	}

	FSlateColor SAudioToolkitOscilloscopePanelWidget::GetAmplitudeRulerBackgroundColor() const
	{
		return AmplitudeRulerBackgroundColor;
	}

	FSlateColor SAudioToolkitOscilloscopePanelWidget::GetTimeRulerBackgroundColor() const
	{
		return TimeRulerBackgroundColor;
	}

	void SAudioToolkitOscilloscopePanelWidget::ApplyRulerSettings(const FAudioToolkitRulerSettings& InAmplitudeSettings, const FAudioToolkitRulerSettings& InTimeSettings)
	{
		using namespace AudioToolkitOscilloscopePanelWidgetPrivate;

		AmplitudeRulerSettings = InAmplitudeSettings;
		TimeRulerSettings = InTimeSettings;

		AmplitudeRulerWidget->SetSettings(AmplitudeRulerSettings);
		TimeRulerWidget->SetSettings(GetTimeRulerSettingsForUnit(TimeRulerSettings, TimeUnit, AuthoredSettings.TimeUnit));

		const bool bAmplitudeSideChanged = !BuiltAmplitudeRulerSide.IsSet() || BuiltAmplitudeRulerSide.GetValue() != AmplitudeRulerSettings.Side;
		const bool bTimeSideChanged = !BuiltTimeRulerSide.IsSet() || BuiltTimeRulerSide.GetValue() != TimeRulerSettings.Side;
		const bool bSidesChanged = bAmplitudeSideChanged || bTimeSideChanged;

		if (bSidesChanged)
		{
			RebuildLayout();
		}
	}

	void SAudioToolkitOscilloscopePanelWidget::RebuildLayout()
	{
		if (!LayoutGrid.IsValid())
		{
			return;
		}

		BuiltAmplitudeRulerSide = AmplitudeRulerSettings.Side;
		BuiltTimeRulerSide = TimeRulerSettings.Side;

		// Column and row 1 hold the plot; 0 and 2 are the cells before and after it, empty unless a ruler sits there.
		const int32 AmplitudeRulerColumn = AmplitudeRulerSettings.Side == EAudioToolkitRulerSide::LeftOrTop ? 0 : 2;
		const int32 TimeRulerRow = TimeRulerSettings.Side == EAudioToolkitRulerSide::LeftOrTop ? 0 : 2;

		LayoutGrid->ClearChildren();

		// Plot
		LayoutGrid->AddSlot(1, 1)
		[
			PlotWidget.ToSharedRef()
		];

		// Amplitude ruler
		LayoutGrid->AddSlot(AmplitudeRulerColumn, 1)
		[
			AmplitudeRulerBand.ToSharedRef()
		];

		// Time ruler
		LayoutGrid->AddSlot(1, TimeRulerRow)
		[
			TimeRulerBand.ToSharedRef()
		];
	}

	void SAudioToolkitOscilloscopePanelWidget::UpdateTimeRuler()
	{
		using namespace AudioToolkitOscilloscopePanelWidgetPrivate;

		if (!TimeRulerWidget.IsValid())
		{
			return;
		}

		const uint32 DataSampleRate = WaveformViewerWidget.IsValid() ? WaveformViewerWidget->GetSampleRate() : 0;
		TimeRulerSampleRate = GetTimeRulerSampleRate(DataSampleRate);

		const double AxisEnd = WaveformUtils::GetTimeAxisEnd(DesiredTimeWindowMs, TimeUnit, TimeRulerSampleRate);
		TimeRulerWidget->SetMapper(MakeLinearMapper(0.0f, static_cast<float>(AxisEnd)));

		switch (TimeUnit)
		{
		case EAudioToolkitWaveformTimeUnit::Seconds:
			TimeRulerWidget->SetUnitsText(LOCTEXT("TimeUnitSeconds", "s"));
			break;

		case EAudioToolkitWaveformTimeUnit::Samples:
			TimeRulerWidget->SetUnitsText(LOCTEXT("TimeUnitSamples", "samples"));
			break;

		default:
			TimeRulerWidget->SetUnitsText(LOCTEXT("TimeUnitMilliseconds", "ms"));
			break;
		}
	}

	void SAudioToolkitOscilloscopePanelWidget::SetTimeUnit(const EAudioToolkitWaveformTimeUnit InTimeUnit)
	{
		if (InTimeUnit == TimeUnit)
		{
			return;
		}

		TimeUnit = InTimeUnit;

		if (TimeRulerWidget.IsValid())
		{
			TimeRulerWidget->SetSettings(AudioToolkitOscilloscopePanelWidgetPrivate::GetTimeRulerSettingsForUnit(TimeRulerSettings, TimeUnit, AuthoredSettings.TimeUnit));
		}

		UpdateTimeRuler();
	}

	void SAudioToolkitOscilloscopePanelWidget::SetAmplitudeUnit(const EAudioToolkitWaveformAmplitudeUnit InAmplitudeUnit)
	{
		AmplitudeUnit = InAmplitudeUnit;

		if (!AmplitudeRulerWidget.IsValid())
		{
			return;
		}

		if (AmplitudeUnit == EAudioToolkitWaveformAmplitudeUnit::Decibels)
		{
			AmplitudeRulerWidget->SetLabelFormatter([](double InValue, int32 InDecimals) { return WaveformUtils::FormatAmplitudeDecibels(InValue); });
			AmplitudeRulerWidget->SetUnitsText(LOCTEXT("AmplitudeUnitDecibels", "dB"));
		}
		else
		{
			AmplitudeRulerWidget->SetLabelFormatter(FAudioToolkitRulerLabelFormatter());
			AmplitudeRulerWidget->SetUnitsText(FText::GetEmpty());
		}
	}

	FMargin SAudioToolkitOscilloscopePanelWidget::GetContentPadding() const
	{
		// The rulers span the plot exactly, so their end labels can paint past the plot's edges.
		const float AmplitudeOverhang = AmplitudeRulerWidget.IsValid() ? AmplitudeRulerWidget->GetLabelOverhang() : 0.0f;
		const float TimeOverhang = TimeRulerWidget.IsValid() ? TimeRulerWidget->GetLabelOverhang() : 0.0f;

		return FMargin(TimeOverhang, AmplitudeOverhang);
	}

	EVisibility SAudioToolkitOscilloscopePanelWidget::GetGridVisibility() const
	{
		return bShowGrid.Get() ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
	}

	FSlateColor SAudioToolkitOscilloscopePanelWidget::GetFollowGridColor() const
	{
		return GridWidgetTime.IsValid() ? GridWidgetTime->GetGridColor() : AxisGridWidgetSettingsDefaults::GetDefaultGridColor();
	}

	float SAudioToolkitOscilloscopePanelWidget::GetFollowGridThickness() const
	{
		return GridWidgetTime.IsValid() ? GridWidgetTime->GetGridThickness() : AxisGridWidgetSettingsDefaults::GridThickness;
	}

	void SAudioToolkitOscilloscopePanelWidget::SetData(const FAudioToolkitFixedSampledSequenceView& InData)
	{
		if (!WaveformViewerWidget.IsValid())
		{
			return;
		}

		WaveformViewerWidget->SetData(InData);

		// An empty view has no rate, so the axis returns to the fallback rate.
		const bool bSampleAxisRateChanged = TimeUnit == EAudioToolkitWaveformTimeUnit::Samples && AudioToolkitOscilloscopePanelWidgetPrivate::GetTimeRulerSampleRate(InData.SampleRate) != TimeRulerSampleRate;

		if (bSampleAxisRateChanged)
		{
			UpdateTimeRuler();
		}
	}

	void SAudioToolkitOscilloscopePanelWidget::Tick(const FGeometry& InAllottedGeometry, const double InCurrentTime, const float InDeltaTime)
	{
		SCompoundWidget::Tick(InAllottedGeometry, InCurrentTime, InDeltaTime);

		// No-op unless a provider registered this widget as Deferred.
		ReadLatestFromInbox();
	}

	SAudioToolkitOscilloscopePanelWidget::FOnViewRequestChanged& SAudioToolkitOscilloscopePanelWidget::OnViewRequestChanged()
	{
		return ViewRequestChangedDelegate;
	}

	FAudioToolkitViewRequest SAudioToolkitOscilloscopePanelWidget::GetViewRequest() const
	{
		using namespace AudioToolkitOscilloscopePanelWidgetPrivate;

		// The live providers' domain is milliseconds relative to now, so the window trails from zero.
		// The maximum always leaves room for a trigger, so turning one on never re-sizes the capture buffer.
		FAudioToolkitViewRequest ViewRequest;
		ViewRequest.MaxViewRange = { -MaxTimeWindowMs * TriggerWindowMultiplier, 0.0 };

		// With a trigger, the whole capture, so a signal whose period is longer than the time window still finds a crossing.
		ViewRequest.ViewRange = TriggerMode == EAudioToolkitWaveformTriggerMode::None ? FAudioToolkitViewRange{ -DesiredTimeWindowMs, 0.0 } : ViewRequest.MaxViewRange;

		return ViewRequest;
	}

	void SAudioToolkitOscilloscopePanelWidget::SetTimeWindowMs(const float InDesiredMs)
	{
		ApplyTimeWindows(MaxTimeWindowMs, InDesiredMs);
	}

	void SAudioToolkitOscilloscopePanelWidget::SetMaxTimeWindowMs(const float InMaxMs)
	{
		// Re-clamps the current window against the new ceiling.
		ApplyTimeWindows(InMaxMs, DesiredTimeWindowMs);
	}

	void SAudioToolkitOscilloscopePanelWidget::ApplyTimeWindows(const float InMaxMs, const float InDesiredMs)
	{
		const float NewMaxTimeWindowMs = FMath::Clamp(InMaxMs, OscilloscopePanelWidgetSettingsDefaults::MinTimeWindowMs, OscilloscopePanelWidgetSettingsDefaults::AbsoluteMaxTimeWindowMs);
		const float NewDesiredTimeWindowMs = FMath::Clamp(InDesiredMs, OscilloscopePanelWidgetSettingsDefaults::MinTimeWindowMs, NewMaxTimeWindowMs);

		const bool bDesiredChanged = NewDesiredTimeWindowMs != DesiredTimeWindowMs;
		const bool bChanged = bDesiredChanged || NewMaxTimeWindowMs != MaxTimeWindowMs;

		MaxTimeWindowMs = NewMaxTimeWindowMs;
		DesiredTimeWindowMs = NewDesiredTimeWindowMs;

		if (bDesiredChanged)
		{
			if (WaveformViewerWidget.IsValid())
			{
				WaveformViewerWidget->SetTimeWindowMs(DesiredTimeWindowMs);
			}

			UpdateTimeRuler();
		}

		if (bChanged)
		{
			ViewRequestChangedDelegate.Broadcast(GetViewRequest());
		}
	}

	void SAudioToolkitOscilloscopePanelWidget::SetChannel(const int32 InChannel)
	{
		Channel = FMath::Max(InChannel, 1);

		if (WaveformViewerWidget.IsValid())
		{
			WaveformViewerWidget->SetChannel(Channel);
		}
	}

	void SAudioToolkitOscilloscopePanelWidget::SetTriggerMode(const EAudioToolkitWaveformTriggerMode InTriggerMode)
	{
		if (InTriggerMode == TriggerMode)
		{
			return;
		}

		const bool bWasTriggered = TriggerMode != EAudioToolkitWaveformTriggerMode::None;
		const bool bIsTriggered = InTriggerMode != EAudioToolkitWaveformTriggerMode::None;

		TriggerMode = InTriggerMode;

		if (WaveformViewerWidget.IsValid())
		{
			WaveformViewerWidget->SetTriggerMode(TriggerMode);
		}

		if (bWasTriggered != bIsTriggered)
		{
			ViewRequestChangedDelegate.Broadcast(GetViewRequest());
		}
	}

	void SAudioToolkitOscilloscopePanelWidget::SetTriggerThreshold(const float InTriggerThreshold)
	{
		TriggerThreshold = FMath::Clamp(InTriggerThreshold, -1.0f, 1.0f);

		if (WaveformViewerWidget.IsValid())
		{
			WaveformViewerWidget->SetTriggerThreshold(TriggerThreshold);
		}
	}

	void SAudioToolkitOscilloscopePanelWidget::SetAnimatedFill(bool bInAnimatedFill)
	{
		if (BackgroundWidget.IsValid())
		{
			BackgroundWidget->SetAnimatedFill(bInAnimatedFill);
		}
	}

	void SAudioToolkitOscilloscopePanelWidget::SetProceduralFill(const TSharedPtr<IAudioToolkitProceduralFill>& InProceduralFill)
	{
		if (BackgroundWidget.IsValid())
		{
			BackgroundWidget->SetProceduralFill(InProceduralFill);
		}
	}

	FReply SAudioToolkitOscilloscopePanelWidget::OnMouseButtonUp(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
	{
		if (InMouseEvent.GetEffectingButton() != EKeys::RightMouseButton)
		{
			return FReply::Unhandled();
		}

		MenuEntryHelpers::PushContextMenu(AsShared(), InMouseEvent, BuildContextMenu());

		return FReply::Handled();
	}

	TSharedRef<SWidget> SAudioToolkitOscilloscopePanelWidget::BuildContextMenu()
	{
		using namespace MenuEntryHelpers;

		const bool bCloseWindowAfterMenuSelection = false;
		const bool bCloseSelfOnly = false;
		const bool bSearchable = true;

		FMenuBuilder MenuBuilder(bCloseWindowAfterMenuSelection, nullptr, nullptr, bCloseSelfOnly, &FCoreStyle::Get(), bSearchable);

		MenuBuilder.BeginSection("AnalyzerSettings", LOCTEXT("AnalyzerSettingsSection", "Analyzer Settings"));
		{
			// Channel, bounded by the channels the latest data has
			FAudioToolkitSpinBoxMenuEntryParams SpinBoxParams;
			SpinBoxParams.Label = LOCTEXT("ChannelLabel", "Channel");
			SpinBoxParams.MinValue = 1.0f;
			SpinBoxParams.MaxValue = TAttribute<float>::CreateSPLambda(this, [this]()
			{
				const int32 NumChannels = WaveformViewerWidget.IsValid() ? WaveformViewerWidget->GetNumChannels() : 0;

				return static_cast<float>(FMath::Max3(NumChannels, Channel, AuthoredSettings.Channel));
			});
			SpinBoxParams.Delta = 1.0f;
			SpinBoxParams.FractionalDigits = 0;
			SpinBoxParams.Value = TAttribute<float>::CreateSPLambda(this, [this]() { return static_cast<float>(Channel); });
			SpinBoxParams.OnValueChanged = SSpinBox<float>::FOnValueChanged::CreateSPLambda(this, [this](const float InNewValue) { SetChannel(FMath::RoundToInt32(InNewValue)); });
			SpinBoxParams.ResetValue = MakeResetValue<float>(this, [this]() { return static_cast<float>(FMath::Max(AuthoredSettings.Channel, 1)); });

			AddSpinBoxMenuEntry(SpinBoxParams, MenuBuilder, ContextMenuLayout);
		}
		MenuBuilder.EndSection();

		MenuBuilder.BeginSection("Trigger", LOCTEXT("TriggerSection", "Trigger"));
		AddTriggerMenuEntries(MenuBuilder);
		MenuBuilder.EndSection();

		MenuBuilder.BeginSection("TimeAxis", LOCTEXT("TimeAxisSection", "X Axis (Time)"));
		AddTimeAxisMenuEntries(MenuBuilder);
		MenuBuilder.EndSection();

		MenuBuilder.BeginSection("AmplitudeAxis", LOCTEXT("AmplitudeAxisSection", "Y Axis (Amplitude)"));
		AddAmplitudeAxisMenuEntries(MenuBuilder);
		MenuBuilder.EndSection();

		// A section left without entries renders no heading; FMenuBuilder only applies it once a first entry is added.
		MenuBuilder.BeginSection("BackgroundStyle", LOCTEXT("BackgroundStyleSection", "Background Style"));
		if (BackgroundWidget.IsValid())
		{
			BackgroundWidget->AddContextMenuEntries(MenuBuilder, ContextMenuLayout);
		}
		MenuBuilder.EndSection();

		MenuBuilder.BeginSection("OscilloscopeStyle", LOCTEXT("OscilloscopeStyleSection", "Oscilloscope Style"));
		if (WaveformViewerWidget.IsValid())
		{
			WaveformViewerWidget->AddContextMenuEntries(MenuBuilder, ContextMenuLayout);
		}
		MenuBuilder.EndSection();

		MenuBuilder.BeginSection("GridStyle", LOCTEXT("GridStyleSection", "Grid Style"));
		AddGridMenuEntries(MenuBuilder);
		MenuBuilder.EndSection();

		return MenuBuilder.MakeWidget();
	}

	void SAudioToolkitOscilloscopePanelWidget::AddTriggerMenuEntries(FMenuBuilder& OutMenuBuilder)
	{
		using namespace MenuEntryHelpers;

		// Options in enum order, so an option's index is its enum value.
		{
			FAudioToolkitChoiceMenuEntryParams ChoiceParams;
			ChoiceParams.Label = LOCTEXT("TriggerModeLabel", "Mode");
			ChoiceParams.ToolTip = LOCTEXT("TriggerModeTooltip", "Which crossing of the threshold the trace starts at. None shows the newest samples.");
			ChoiceParams.Options = { LOCTEXT("TriggerModeNone", "None"), LOCTEXT("TriggerModeRising", "Rising"), LOCTEXT("TriggerModeFalling", "Falling") };
			ChoiceParams.SelectedIndex = TAttribute<int32>::CreateSPLambda(this, [this]() { return static_cast<int32>(TriggerMode); });
			ChoiceParams.OnSelected = TDelegate<void(int32)>::CreateSPLambda(this, [this](const int32 InIndex) { SetTriggerMode(static_cast<EAudioToolkitWaveformTriggerMode>(InIndex)); });
			ChoiceParams.ResetIndex = MakeResetValue<int32>(this, [this]() { return static_cast<int32>(AuthoredSettings.TriggerMode); });

			AddChoiceMenuEntry(ChoiceParams, OutMenuBuilder, ContextMenuLayout);
		}

		{
			FAudioToolkitSpinBoxMenuEntryParams SpinBoxParams;
			SpinBoxParams.Label = LOCTEXT("TriggerThresholdLabel", "Threshold");
			SpinBoxParams.MinValue = -1.0f;
			SpinBoxParams.MaxValue = 1.0f;
			SpinBoxParams.Delta = 0.01f;
			SpinBoxParams.FractionalDigits = 2;
			SpinBoxParams.Value = TAttribute<float>::CreateSPLambda(this, [this]() { return TriggerThreshold; });
			SpinBoxParams.OnValueChanged = SSpinBox<float>::FOnValueChanged::CreateSP(this, &SAudioToolkitOscilloscopePanelWidget::SetTriggerThreshold);
			SpinBoxParams.ResetValue = MakeResetValue<float>(this, [this]() { return FMath::Clamp(AuthoredSettings.TriggerThreshold, -1.0f, 1.0f); });

			AddSpinBoxMenuEntry(SpinBoxParams, OutMenuBuilder, ContextMenuLayout);
		}
	}

	void SAudioToolkitOscilloscopePanelWidget::AddTimeAxisMenuEntries(FMenuBuilder& OutMenuBuilder)
	{
		using namespace MenuEntryHelpers;

		// Options in enum order, so an option's index is its enum value.
		{
			FAudioToolkitChoiceMenuEntryParams ChoiceParams;
			ChoiceParams.Label = LOCTEXT("TimeUnitLabel", "Unit");
			ChoiceParams.ToolTip = LOCTEXT("TimeUnitTooltip", "Unit of the time ruler labels and the time window.");
			ChoiceParams.Options = { LOCTEXT("TimeUnitMillisecondsOption", "ms"), LOCTEXT("TimeUnitSecondsOption", "s"), LOCTEXT("TimeUnitSamplesOption", "samples") };
			ChoiceParams.SelectedIndex = TAttribute<int32>::CreateSPLambda(this, [this]() { return static_cast<int32>(TimeUnit); });
			ChoiceParams.OnSelected = TDelegate<void(int32)>::CreateSPLambda(this, [this](const int32 InIndex) { SetTimeUnit(static_cast<EAudioToolkitWaveformTimeUnit>(InIndex)); });
			ChoiceParams.ResetIndex = MakeResetValue<int32>(this, [this]() { return static_cast<int32>(AuthoredSettings.TimeUnit); });

			AddChoiceMenuEntry(ChoiceParams, OutMenuBuilder, ContextMenuLayout);
		}

		// Time window, in the time unit: the label, bounds and step follow the unit.
		// Steps of 0.1 ms in ms, 1 ms in s, the finest step the time ruler labels, and whole samples in samples.
		// Trailing zeros are dropped, so samples show no decimals.
		{
			// Samples are whole, rounded to the nearest for bounds and values alike, so a window at a bound shows as that bound.
			// SetTimeWindowMs clamps a rounded bound back into the window range.
			const auto ToTimeUnits = [this](const float InMs)
			{
				const double Units = InMs * GetTimeUnitsPerMs();

				return static_cast<float>(TimeUnit == EAudioToolkitWaveformTimeUnit::Samples ? FMath::RoundToDouble(Units) : Units);
			};

			FAudioToolkitSpinBoxMenuEntryParams SpinBoxParams;
			SpinBoxParams.Label = TAttribute<FText>::CreateSPLambda(this, [this]()
			{
				switch (TimeUnit)
				{
				case EAudioToolkitWaveformTimeUnit::Seconds:
					return LOCTEXT("TimeWindowSecondsLabel", "Window (s)");

				case EAudioToolkitWaveformTimeUnit::Samples:
					return LOCTEXT("TimeWindowSamplesLabel", "Window (samples)");

				default:
					return LOCTEXT("TimeWindowMillisecondsLabel", "Window (ms)");
				}
			});
			SpinBoxParams.ToolTip = LOCTEXT("TimeWindowTooltip", "Length of time the trace shows.");
			SpinBoxParams.MinValue = TAttribute<float>::CreateSPLambda(this, [ToTimeUnits]() { return ToTimeUnits(OscilloscopePanelWidgetSettingsDefaults::MinTimeWindowMs); });
			SpinBoxParams.MaxValue = TAttribute<float>::CreateSPLambda(this, [this, ToTimeUnits]() { return ToTimeUnits(MaxTimeWindowMs); });
			SpinBoxParams.Delta = TAttribute<float>::CreateSPLambda(this, [this]()
			{
				switch (TimeUnit)
				{
				case EAudioToolkitWaveformTimeUnit::Seconds:
					return 0.001f;

				case EAudioToolkitWaveformTimeUnit::Samples:
					return 1.0f;

				default:
					return 0.1f;
				}
			});
			SpinBoxParams.FractionalDigits = 4;
			SpinBoxParams.MinFractionalDigits = 0;
			SpinBoxParams.Value = TAttribute<float>::CreateSPLambda(this, [this, ToTimeUnits]() { return ToTimeUnits(DesiredTimeWindowMs); });
			const auto GetResetMs = [this]()
			{
				return FMath::Clamp(AuthoredSettings.TimeWindowMs, OscilloscopePanelWidgetSettingsDefaults::MinTimeWindowMs, MaxTimeWindowMs);
			};

			SpinBoxParams.OnValueChanged = SSpinBox<float>::FOnValueChanged::CreateSPLambda(this, [this, ToTimeUnits, GetResetMs](const float InNewValue)
			{
				const double UnitsPerMs = GetTimeUnitsPerMs();
				if (UnitsPerMs <= 0.0)
				{
					return;
				}

				// The reset value, rounded like the display, restores the exact authored window.
				const float ResetMs = GetResetMs();
				if (InNewValue == ToTimeUnits(ResetMs))
				{
					SetTimeWindowMs(ResetMs);
					return;
				}

				SetTimeWindowMs(static_cast<float>(InNewValue / UnitsPerMs));
			});
			// Rounded like the displayed value, so the row compares equal once reset.
			SpinBoxParams.ResetValue = MakeResetValue<float>(this, [ToTimeUnits, GetResetMs]()
			{
				return ToTimeUnits(GetResetMs());
			});

			AddSpinBoxMenuEntry(SpinBoxParams, OutMenuBuilder, ContextMenuLayout);
		}

		{
			FAudioToolkitCheckBoxMenuEntryParams CheckBoxParams;
			CheckBoxParams.Label = LOCTEXT("TimeRulerAboveLabel", "Ruler Above");
			CheckBoxParams.ToolTip = LOCTEXT("TimeRulerAboveTooltip", "Places the time ruler above the plot instead of below it.");
			CheckBoxParams.IsChecked = TAttribute<bool>::CreateSPLambda(this, [this]() { return TimeRulerSettings.Side == EAudioToolkitRulerSide::LeftOrTop; });
			CheckBoxParams.OnCheckedChanged = TDelegate<void(bool)>::CreateSPLambda(this, [this](const bool bInAbove)
			{
				FAudioToolkitRulerSettings NewTimeRulerSettings = TimeRulerSettings;
				NewTimeRulerSettings.Side = bInAbove ? EAudioToolkitRulerSide::LeftOrTop : EAudioToolkitRulerSide::RightOrBottom;

				ApplyRulerSettings(AmplitudeRulerSettings, NewTimeRulerSettings);
			});
			CheckBoxParams.ResetValue = MakeResetValue<bool>(this, [this]() { return AuthoredSettings.TimeRulerSettings.Side == EAudioToolkitRulerSide::LeftOrTop; });

			AddCheckBoxMenuEntry(CheckBoxParams, OutMenuBuilder, ContextMenuLayout);
		}

		{
			FAudioToolkitCheckBoxMenuEntryParams CheckBoxParams;
			CheckBoxParams.Label = LOCTEXT("ShowTimeUnitsLabel", "Show Units");
			CheckBoxParams.ToolTip = LOCTEXT("ShowTimeUnitsTooltip", "Appends the time unit to each time ruler label.");
			CheckBoxParams.IsChecked = TAttribute<bool>::CreateSPLambda(this, [this]() { return TimeRulerSettings.bShowLabelUnits; });
			CheckBoxParams.OnCheckedChanged = TDelegate<void(bool)>::CreateSPLambda(this, [this](const bool bInShowUnits)
			{
				FAudioToolkitRulerSettings NewTimeRulerSettings = TimeRulerSettings;
				NewTimeRulerSettings.bShowLabelUnits = bInShowUnits;

				ApplyRulerSettings(AmplitudeRulerSettings, NewTimeRulerSettings);
			});
			CheckBoxParams.ResetValue = MakeResetValue<bool>(this, [this]() { return AuthoredSettings.TimeRulerSettings.bShowLabelUnits; });

			AddCheckBoxMenuEntry(CheckBoxParams, OutMenuBuilder, ContextMenuLayout);
		}

		AddColorMenuEntry(
			LOCTEXT("TimeRulerBackgroundLabel", "Ruler Background"),
			TAttribute<FLinearColor>::CreateSPLambda(this, [this]() { return TimeRulerBackgroundColor; }),
			FOnLinearColorValueChanged::CreateSPLambda(this, [this](const FLinearColor InNewColor) { TimeRulerBackgroundColor = InNewColor; }),
			AsShared(),
			OutMenuBuilder,
			ContextMenuLayout,
			MakeResetValue<FLinearColor>(this, [this]() { return AuthoredSettings.TimeRulerBackgroundColor; })
		);
	}

	void SAudioToolkitOscilloscopePanelWidget::AddAmplitudeAxisMenuEntries(FMenuBuilder& OutMenuBuilder)
	{
		using namespace MenuEntryHelpers;

		// Options in enum order, so an option's index is its enum value.
		{
			FAudioToolkitChoiceMenuEntryParams ChoiceParams;
			ChoiceParams.Label = LOCTEXT("AmplitudeUnitLabel", "Unit");
			ChoiceParams.ToolTip = LOCTEXT("AmplitudeUnitTooltip", "Unit of the amplitude ruler labels.");
			ChoiceParams.Options = { LOCTEXT("AmplitudeUnitLinearOption", "Linear"), LOCTEXT("AmplitudeUnitDecibelsOption", "dB") };
			ChoiceParams.SelectedIndex = TAttribute<int32>::CreateSPLambda(this, [this]() { return static_cast<int32>(AmplitudeUnit); });
			ChoiceParams.OnSelected = TDelegate<void(int32)>::CreateSPLambda(this, [this](const int32 InIndex) { SetAmplitudeUnit(static_cast<EAudioToolkitWaveformAmplitudeUnit>(InIndex)); });
			ChoiceParams.ResetIndex = MakeResetValue<int32>(this, [this]() { return static_cast<int32>(AuthoredSettings.AmplitudeUnit); });

			AddChoiceMenuEntry(ChoiceParams, OutMenuBuilder, ContextMenuLayout);
		}

		{
			FAudioToolkitCheckBoxMenuEntryParams CheckBoxParams;
			CheckBoxParams.Label = LOCTEXT("AmplitudeRulerLeftLabel", "Ruler Left");
			CheckBoxParams.ToolTip = LOCTEXT("AmplitudeRulerLeftTooltip", "Places the amplitude ruler left of the plot instead of right of it.");
			CheckBoxParams.IsChecked = TAttribute<bool>::CreateSPLambda(this, [this]() { return AmplitudeRulerSettings.Side == EAudioToolkitRulerSide::LeftOrTop; });
			CheckBoxParams.OnCheckedChanged = TDelegate<void(bool)>::CreateSPLambda(this, [this](const bool bInLeft)
			{
				FAudioToolkitRulerSettings NewAmplitudeRulerSettings = AmplitudeRulerSettings;
				NewAmplitudeRulerSettings.Side = bInLeft ? EAudioToolkitRulerSide::LeftOrTop : EAudioToolkitRulerSide::RightOrBottom;

				ApplyRulerSettings(NewAmplitudeRulerSettings, TimeRulerSettings);
			});
			CheckBoxParams.ResetValue = MakeResetValue<bool>(this, [this]() { return AuthoredSettings.AmplitudeRulerSettings.Side == EAudioToolkitRulerSide::LeftOrTop; });

			AddCheckBoxMenuEntry(CheckBoxParams, OutMenuBuilder, ContextMenuLayout);
		}

		{
			FAudioToolkitCheckBoxMenuEntryParams CheckBoxParams;
			CheckBoxParams.Label = LOCTEXT("ShowAmplitudeUnitsLabel", "Show Units");
			CheckBoxParams.ToolTip = LOCTEXT("ShowAmplitudeUnitsTooltip", "Appends dB to each amplitude ruler label while the labels are in dB.");
			CheckBoxParams.IsChecked = TAttribute<bool>::CreateSPLambda(this, [this]() { return AmplitudeRulerSettings.bShowLabelUnits; });
			CheckBoxParams.OnCheckedChanged = TDelegate<void(bool)>::CreateSPLambda(this, [this](const bool bInShowUnits)
			{
				FAudioToolkitRulerSettings NewAmplitudeRulerSettings = AmplitudeRulerSettings;
				NewAmplitudeRulerSettings.bShowLabelUnits = bInShowUnits;

				ApplyRulerSettings(NewAmplitudeRulerSettings, TimeRulerSettings);
			});
			CheckBoxParams.ResetValue = MakeResetValue<bool>(this, [this]() { return AuthoredSettings.AmplitudeRulerSettings.bShowLabelUnits; });

			AddCheckBoxMenuEntry(CheckBoxParams, OutMenuBuilder, ContextMenuLayout);
		}

		AddColorMenuEntry(
			LOCTEXT("AmplitudeRulerBackgroundLabel", "Ruler Background"),
			TAttribute<FLinearColor>::CreateSPLambda(this, [this]() { return AmplitudeRulerBackgroundColor; }),
			FOnLinearColorValueChanged::CreateSPLambda(this, [this](const FLinearColor InNewColor) { AmplitudeRulerBackgroundColor = InNewColor; }),
			AsShared(),
			OutMenuBuilder,
			ContextMenuLayout,
			MakeResetValue<FLinearColor>(this, [this]() { return AuthoredSettings.AmplitudeRulerBackgroundColor; })
		);
	}

	void SAudioToolkitOscilloscopePanelWidget::AddGridMenuEntries(FMenuBuilder& OutMenuBuilder)
	{
		using namespace MenuEntryHelpers;

		if (!bShowGrid.IsBound())
		{
			FAudioToolkitCheckBoxMenuEntryParams CheckBoxParams;
			CheckBoxParams.Label = LOCTEXT("ShowGridLabel", "Show Grid");
			CheckBoxParams.ToolTip = LOCTEXT("ShowGridTooltip", "Toggles the grid overlays.");
			CheckBoxParams.IsChecked = TAttribute<bool>::CreateSPLambda(this, [this]() { return bShowGrid.Get(); });
			CheckBoxParams.OnCheckedChanged = TDelegate<void(bool)>::CreateSPLambda(this, [this](const bool bInShowGrid) { bShowGrid = bInShowGrid; });
			CheckBoxParams.ResetValue = MakeResetValue<bool>(this, [this]() { return AuthoredSettings.bShowGrid; });

			AddCheckBoxMenuEntry(CheckBoxParams, OutMenuBuilder, ContextMenuLayout);
		}

		{
			FAudioToolkitCheckBoxMenuEntryParams CheckBoxParams;
			CheckBoxParams.Label = LOCTEXT("GridFollowsRulersLabel", "Follow Rulers");
			CheckBoxParams.ToolTip = LOCTEXT("GridFollowsRulersTooltip", "Places the grid lines on the ruler hashes instead of splitting the plot evenly.");
			CheckBoxParams.IsChecked = TAttribute<bool>::CreateSPLambda(this, [this]() { return bGridFollowsRulers; });
			CheckBoxParams.OnCheckedChanged = TDelegate<void(bool)>::CreateSPLambda(this, [this](const bool bInFollows)
			{
				bGridFollowsRulers = bInFollows;

				ApplyGridLineSources();
			});
			CheckBoxParams.ResetValue = MakeResetValue<bool>(this, [this]() { return AuthoredSettings.bGridFollowsRulers; });

			AddCheckBoxMenuEntry(CheckBoxParams, OutMenuBuilder, ContextMenuLayout);
		}

		if (GridWidgetTime.IsValid())
		{
			GridWidgetTime->AddContextMenuEntries(OutMenuBuilder, ContextMenuLayout);
		}

		// No-op while the amplitude grid's style attributes are bound to follow the time grid.
		if (GridWidgetAmplitude.IsValid())
		{
			GridWidgetAmplitude->AddContextMenuEntries(OutMenuBuilder, ContextMenuLayout);
		}
	}

	double SAudioToolkitOscilloscopePanelWidget::GetTimeUnitsPerMs() const
	{
		switch (TimeUnit)
		{
		case EAudioToolkitWaveformTimeUnit::Seconds:
			return 0.001;

		// The rate the time ruler counts samples at, so the menu and the ruler agree.
		case EAudioToolkitWaveformTimeUnit::Samples:
			return static_cast<double>(TimeRulerSampleRate) * 0.001;

		default:
			return 1.0;
		}
	}
}

#undef LOCTEXT_NAMESPACE
