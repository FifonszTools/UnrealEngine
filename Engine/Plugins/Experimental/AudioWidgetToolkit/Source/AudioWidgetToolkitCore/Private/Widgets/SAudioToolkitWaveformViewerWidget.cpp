// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SAudioToolkitWaveformViewerWidget.h"

#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Rendering/DrawElements.h"
#include "Utils/AudioToolkitMenuEntryHelpers.h"
#include "Utils/AudioToolkitWaveformUtils.h"

#define LOCTEXT_NAMESPACE "AudioToolkitWaveformViewerWidget"

namespace UE::Audio::WidgetToolkit
{
	namespace AudioToolkitWaveformViewerWidgetPrivate
	{
		// The menu edits plain colours; one matching the authored colour restores it, keeping its colour rule.
		FSlateColor MakeMenuColor(const FLinearColor& InNewColor, const FSlateColor& InAuthoredColor)
		{
			if (InNewColor.Equals(InAuthoredColor.GetSpecifiedColor()))
			{
				return InAuthoredColor;
			}

			return FSlateColor(InNewColor);
		}
	}

	void SAudioToolkitWaveformViewerWidget::Construct(const FArguments& InArgs)
	{
		Settings.LineColor = InArgs._LineColor;
		Settings.LineThickness = InArgs._LineThickness;
		Settings.DesiredSize = InArgs._DesiredSize;
		Settings.bShowZeroLine = InArgs._ShowZeroLine;
		Settings.ZeroLineColor = InArgs._ZeroLineColor;
		Settings.ZeroLineThickness = InArgs._ZeroLineThickness;
		Settings.bShowTriggerLine = InArgs._ShowTriggerLine;
		Settings.TriggerLineColor = InArgs._TriggerLineColor;
		Settings.TriggerLineThickness = InArgs._TriggerLineThickness;

		AuthoredSettings.LineColor = Settings.LineColor.Get();
		AuthoredSettings.LineThickness = Settings.LineThickness.Get();
		AuthoredSettings.DesiredSize = Settings.DesiredSize.Get();
		AuthoredSettings.bShowZeroLine = Settings.bShowZeroLine.Get();
		AuthoredSettings.ZeroLineColor = Settings.ZeroLineColor.Get();
		AuthoredSettings.ZeroLineThickness = Settings.ZeroLineThickness.Get();
		AuthoredSettings.bShowTriggerLine = Settings.bShowTriggerLine.Get();
		AuthoredSettings.TriggerLineColor = Settings.TriggerLineColor.Get();
		AuthoredSettings.TriggerLineThickness = Settings.TriggerLineThickness.Get();

		TimeWindowMs = InArgs._TimeWindowMs;
		Channel = InArgs._Channel;
		TriggerMode = InArgs._TriggerMode;
		TriggerThreshold = InArgs._TriggerThreshold;

		// A bound desired size only changes through volatility, which repaints without a prepass unless asked to.
		bVolatilityAlwaysInvalidatesPrepass = Settings.DesiredSize.IsBound();
	}

	void SAudioToolkitWaveformViewerWidget::SetSettings(const FAudioToolkitWaveformViewerWidgetSettings& InSettings)
	{
		AuthoredSettings = InSettings;

		if (!Settings.LineColor.IsBound())
		{
			Settings.LineColor = InSettings.LineColor;
		}

		if (!Settings.LineThickness.IsBound())
		{
			Settings.LineThickness = InSettings.LineThickness;
		}

		if (!Settings.DesiredSize.IsBound())
		{
			Settings.DesiredSize = InSettings.DesiredSize;
		}

		if (!Settings.bShowZeroLine.IsBound())
		{
			Settings.bShowZeroLine = InSettings.bShowZeroLine;
		}

		if (!Settings.ZeroLineColor.IsBound())
		{
			Settings.ZeroLineColor = InSettings.ZeroLineColor;
		}

		if (!Settings.ZeroLineThickness.IsBound())
		{
			Settings.ZeroLineThickness = InSettings.ZeroLineThickness;
		}

		if (!Settings.bShowTriggerLine.IsBound())
		{
			Settings.bShowTriggerLine = InSettings.bShowTriggerLine;
		}

		if (!Settings.TriggerLineColor.IsBound())
		{
			Settings.TriggerLineColor = InSettings.TriggerLineColor;
		}

		if (!Settings.TriggerLineThickness.IsBound())
		{
			Settings.TriggerLineThickness = InSettings.TriggerLineThickness;
		}

		Invalidate(EInvalidateWidgetReason::Layout | EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitWaveformViewerWidget::AddContextMenuEntries(FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout)
	{
		using namespace MenuEntryHelpers;

		if (!Settings.LineColor.IsBound())
		{
			AddColorMenuEntry(
				LOCTEXT("LineColorLabel", "Line Color"),
				TAttribute<FLinearColor>::CreateSP(this, &SAudioToolkitWaveformViewerWidget::GetLineColor),
				FOnLinearColorValueChanged::CreateSP(this, &SAudioToolkitWaveformViewerWidget::HandleLineColorChanged),
				AsShared(),
				OutMenuBuilder,
				InLayout,
				MakeResetValue<FLinearColor>(this, [this]() { return AuthoredSettings.LineColor.GetSpecifiedColor(); })
			);
		}

		if (!Settings.LineThickness.IsBound())
		{
			FAudioToolkitSpinBoxMenuEntryParams SpinBoxParams;
			SpinBoxParams.Label = LOCTEXT("LineThicknessLabel", "Line Thickness");
			SpinBoxParams.MinValue = 0.1f;
			SpinBoxParams.MaxValue = 10.0f;
			SpinBoxParams.Delta = 0.1f;
			SpinBoxParams.FractionalDigits = 1;
			SpinBoxParams.Value = TAttribute<float>::CreateSP(this, &SAudioToolkitWaveformViewerWidget::GetLineThickness);
			SpinBoxParams.OnValueChanged = SSpinBox<float>::FOnValueChanged::CreateSP(this, &SAudioToolkitWaveformViewerWidget::HandleLineThicknessChanged);
			SpinBoxParams.ResetValue = MakeResetValue<float>(this, [this]() { return AuthoredSettings.LineThickness; });

			AddSpinBoxMenuEntry(SpinBoxParams, OutMenuBuilder, InLayout);
		}

		if (!Settings.bShowZeroLine.IsBound())
		{
			FAudioToolkitCheckBoxMenuEntryParams CheckBoxParams;
			CheckBoxParams.Label = LOCTEXT("ShowZeroLineLabel", "Show Zero Line");
			CheckBoxParams.ToolTip = LOCTEXT("ShowZeroLineTooltip", "Toggles the line at zero amplitude.");
			CheckBoxParams.IsChecked = TAttribute<bool>::CreateSP(this, &SAudioToolkitWaveformViewerWidget::IsShowZeroLineChecked);
			CheckBoxParams.OnCheckedChanged = TDelegate<void(bool)>::CreateSP(this, &SAudioToolkitWaveformViewerWidget::HandleShowZeroLineChanged);
			CheckBoxParams.ResetValue = MakeResetValue<bool>(this, [this]() { return AuthoredSettings.bShowZeroLine; });

			AddCheckBoxMenuEntry(CheckBoxParams, OutMenuBuilder, InLayout);
		}

		if (!Settings.ZeroLineColor.IsBound())
		{
			AddColorMenuEntry(
				LOCTEXT("ZeroLineColorLabel", "Zero Line Color"),
				TAttribute<FLinearColor>::CreateSP(this, &SAudioToolkitWaveformViewerWidget::GetZeroLineColor),
				FOnLinearColorValueChanged::CreateSP(this, &SAudioToolkitWaveformViewerWidget::HandleZeroLineColorChanged),
				AsShared(),
				OutMenuBuilder,
				InLayout,
				MakeResetValue<FLinearColor>(this, [this]() { return AuthoredSettings.ZeroLineColor.GetSpecifiedColor(); })
			);
		}

		if (!Settings.ZeroLineThickness.IsBound())
		{
			FAudioToolkitSpinBoxMenuEntryParams SpinBoxParams;
			SpinBoxParams.Label = LOCTEXT("ZeroLineThicknessLabel", "Zero Line Thickness");
			SpinBoxParams.MinValue = 0.1f;
			SpinBoxParams.MaxValue = 10.0f;
			SpinBoxParams.Delta = 0.1f;
			SpinBoxParams.FractionalDigits = 1;
			SpinBoxParams.Value = TAttribute<float>::CreateSP(this, &SAudioToolkitWaveformViewerWidget::GetZeroLineThickness);
			SpinBoxParams.OnValueChanged = SSpinBox<float>::FOnValueChanged::CreateSP(this, &SAudioToolkitWaveformViewerWidget::HandleZeroLineThicknessChanged);
			SpinBoxParams.ResetValue = MakeResetValue<float>(this, [this]() { return AuthoredSettings.ZeroLineThickness; });

			AddSpinBoxMenuEntry(SpinBoxParams, OutMenuBuilder, InLayout);
		}

		if (!Settings.bShowTriggerLine.IsBound())
		{
			FAudioToolkitCheckBoxMenuEntryParams CheckBoxParams;
			CheckBoxParams.Label = LOCTEXT("ShowTriggerLineLabel", "Show Trigger Line");
			CheckBoxParams.ToolTip = LOCTEXT("ShowTriggerLineTooltip", "Toggles the trigger threshold line, drawn while a trigger mode is set.");
			CheckBoxParams.IsChecked = TAttribute<bool>::CreateSP(this, &SAudioToolkitWaveformViewerWidget::IsShowTriggerLineChecked);
			CheckBoxParams.OnCheckedChanged = TDelegate<void(bool)>::CreateSP(this, &SAudioToolkitWaveformViewerWidget::HandleShowTriggerLineChanged);
			CheckBoxParams.ResetValue = MakeResetValue<bool>(this, [this]() { return AuthoredSettings.bShowTriggerLine; });

			AddCheckBoxMenuEntry(CheckBoxParams, OutMenuBuilder, InLayout);
		}

		if (!Settings.TriggerLineColor.IsBound())
		{
			AddColorMenuEntry(
				LOCTEXT("TriggerLineColorLabel", "Trigger Line Color"),
				TAttribute<FLinearColor>::CreateSP(this, &SAudioToolkitWaveformViewerWidget::GetTriggerLineColor),
				FOnLinearColorValueChanged::CreateSP(this, &SAudioToolkitWaveformViewerWidget::HandleTriggerLineColorChanged),
				AsShared(),
				OutMenuBuilder,
				InLayout,
				MakeResetValue<FLinearColor>(this, [this]() { return AuthoredSettings.TriggerLineColor.GetSpecifiedColor(); })
			);
		}

		if (!Settings.TriggerLineThickness.IsBound())
		{
			FAudioToolkitSpinBoxMenuEntryParams SpinBoxParams;
			SpinBoxParams.Label = LOCTEXT("TriggerLineThicknessLabel", "Trigger Line Thickness");
			SpinBoxParams.MinValue = 0.1f;
			SpinBoxParams.MaxValue = 10.0f;
			SpinBoxParams.Delta = 0.1f;
			SpinBoxParams.FractionalDigits = 1;
			SpinBoxParams.Value = TAttribute<float>::CreateSP(this, &SAudioToolkitWaveformViewerWidget::GetTriggerLineThickness);
			SpinBoxParams.OnValueChanged = SSpinBox<float>::FOnValueChanged::CreateSP(this, &SAudioToolkitWaveformViewerWidget::HandleTriggerLineThicknessChanged);
			SpinBoxParams.ResetValue = MakeResetValue<float>(this, [this]() { return AuthoredSettings.TriggerLineThickness; });

			AddSpinBoxMenuEntry(SpinBoxParams, OutMenuBuilder, InLayout);
		}
	}

	void SAudioToolkitWaveformViewerWidget::SetTimeWindowMs(float InTimeWindowMs)
	{
		TimeWindowMs = InTimeWindowMs;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitWaveformViewerWidget::SetChannel(int32 InChannel)
	{
		Channel = InChannel;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitWaveformViewerWidget::SetTriggerMode(EAudioToolkitWaveformTriggerMode InTriggerMode)
	{
		TriggerMode = InTriggerMode;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitWaveformViewerWidget::SetTriggerThreshold(float InTriggerThreshold)
	{
		TriggerThreshold = InTriggerThreshold;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	int32 SAudioToolkitWaveformViewerWidget::GetNumChannels() const
	{
		return static_cast<int32>(View.NumDimensions);
	}

	uint32 SAudioToolkitWaveformViewerWidget::GetSampleRate() const
	{
		return View.SampleRate;
	}

	void SAudioToolkitWaveformViewerWidget::HandleLineColorChanged(const FLinearColor InNewColor)
	{
		Settings.LineColor = AudioToolkitWaveformViewerWidgetPrivate::MakeMenuColor(InNewColor, AuthoredSettings.LineColor);

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitWaveformViewerWidget::HandleLineThicknessChanged(const float InNewValue)
	{
		Settings.LineThickness = InNewValue;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	FLinearColor SAudioToolkitWaveformViewerWidget::GetLineColor() const
	{
		return Settings.LineColor.Get().GetSpecifiedColor();
	}

	void SAudioToolkitWaveformViewerWidget::HandleShowZeroLineChanged(const bool bInShowZeroLine)
	{
		Settings.bShowZeroLine = bInShowZeroLine;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	bool SAudioToolkitWaveformViewerWidget::IsShowZeroLineChecked() const
	{
		return Settings.bShowZeroLine.Get();
	}

	void SAudioToolkitWaveformViewerWidget::HandleShowTriggerLineChanged(const bool bInShowTriggerLine)
	{
		Settings.bShowTriggerLine = bInShowTriggerLine;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	bool SAudioToolkitWaveformViewerWidget::IsShowTriggerLineChecked() const
	{
		return Settings.bShowTriggerLine.Get();
	}

	void SAudioToolkitWaveformViewerWidget::HandleZeroLineColorChanged(const FLinearColor InNewColor)
	{
		Settings.ZeroLineColor = AudioToolkitWaveformViewerWidgetPrivate::MakeMenuColor(InNewColor, AuthoredSettings.ZeroLineColor);

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	FLinearColor SAudioToolkitWaveformViewerWidget::GetZeroLineColor() const
	{
		return Settings.ZeroLineColor.Get().GetSpecifiedColor();
	}

	void SAudioToolkitWaveformViewerWidget::HandleZeroLineThicknessChanged(const float InNewValue)
	{
		Settings.ZeroLineThickness = InNewValue;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	float SAudioToolkitWaveformViewerWidget::GetZeroLineThickness() const
	{
		return Settings.ZeroLineThickness.Get();
	}

	void SAudioToolkitWaveformViewerWidget::HandleTriggerLineColorChanged(const FLinearColor InNewColor)
	{
		Settings.TriggerLineColor = AudioToolkitWaveformViewerWidgetPrivate::MakeMenuColor(InNewColor, AuthoredSettings.TriggerLineColor);

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	FLinearColor SAudioToolkitWaveformViewerWidget::GetTriggerLineColor() const
	{
		return Settings.TriggerLineColor.Get().GetSpecifiedColor();
	}

	void SAudioToolkitWaveformViewerWidget::HandleTriggerLineThicknessChanged(const float InNewValue)
	{
		Settings.TriggerLineThickness = InNewValue;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	float SAudioToolkitWaveformViewerWidget::GetLineThickness() const
	{
		return Settings.LineThickness.Get();
	}

	float SAudioToolkitWaveformViewerWidget::GetTriggerLineThickness() const
	{
		return Settings.TriggerLineThickness.Get();
	}

	void SAudioToolkitWaveformViewerWidget::SetData(const FAudioToolkitFixedSampledSequenceView& InData)
	{
		// Borrow the view directly; the provider owns a stable backing buffer, so no copy is needed (game thread only).
		View = InData;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	FVector2D SAudioToolkitWaveformViewerWidget::ComputeDesiredSize(float InLayoutScaleMultiplier) const
	{
		return Settings.DesiredSize.Get();
	}

	bool SAudioToolkitWaveformViewerWidget::ComputeVolatility() const
	{
		return SLeafWidget::ComputeVolatility()
			|| Settings.LineColor.IsBound()
			|| Settings.LineThickness.IsBound()
			|| Settings.DesiredSize.IsBound()
			|| Settings.bShowZeroLine.IsBound()
			|| Settings.ZeroLineColor.IsBound()
			|| Settings.ZeroLineThickness.IsBound()
			|| Settings.bShowTriggerLine.IsBound()
			|| Settings.TriggerLineColor.IsBound()
			|| Settings.TriggerLineThickness.IsBound();
	}

	int32 SAudioToolkitWaveformViewerWidget::OnPaint(const FPaintArgs& InArgs, const FGeometry& InAllottedGeometry, const FSlateRect& InCullingRect, FSlateWindowElementList& OutDrawElements, int32 InLayerId, const FWidgetStyle& InWidgetStyle, bool bInParentEnabled) const
	{
		const FVector2f LocalSize = InAllottedGeometry.GetLocalSize();
		const ESlateDrawEffect DrawEffects = ShouldBeEnabled(bInParentEnabled) ? ESlateDrawEffect::None : ESlateDrawEffect::DisabledEffect;
		const FLinearColor LineColor = InWidgetStyle.GetColorAndOpacityTint() * Settings.LineColor.Get().GetColor(InWidgetStyle);

		// Each line has its own layer, as Slate may merge compatible batches within a layer out of draw order.
		const int32 ZeroLineLayerId = InLayerId;
		const int32 TriggerLineLayerId = InLayerId + 1;
		const int32 WaveformLayerId = InLayerId + 2;

		if (Settings.bShowZeroLine.Get())
		{
			const float ZeroY = WaveformUtils::SampleToY(0.0f, LocalSize.Y);

			PointsToDraw.Reset(2);
			PointsToDraw.Emplace(0.0f, ZeroY);
			PointsToDraw.Emplace(LocalSize.X, ZeroY);

			FSlateDrawElement::MakeLines(
				OutDrawElements,
				ZeroLineLayerId,
				InAllottedGeometry.ToPaintGeometry(),
				PointsToDraw,
				DrawEffects,
				InWidgetStyle.GetColorAndOpacityTint() * Settings.ZeroLineColor.Get().GetColor(InWidgetStyle),
				true,
				Settings.ZeroLineThickness.Get()
			);
		}

		if (TriggerMode != EAudioToolkitWaveformTriggerMode::None && Settings.bShowTriggerLine.Get())
		{
			const float ThresholdY = WaveformUtils::SampleToY(TriggerThreshold, LocalSize.Y);

			PointsToDraw.Reset(2);
			PointsToDraw.Emplace(0.0f, ThresholdY);
			PointsToDraw.Emplace(LocalSize.X, ThresholdY);

			FSlateDrawElement::MakeLines(
				OutDrawElements,
				TriggerLineLayerId,
				InAllottedGeometry.ToPaintGeometry(),
				PointsToDraw,
				DrawEffects,
				InWidgetStyle.GetColorAndOpacityTint() * Settings.TriggerLineColor.Get().GetColor(InWidgetStyle),
				true,
				Settings.TriggerLineThickness.Get()
			);
		}

		const int32 NumDisplayFrames = WaveformUtils::ComputeNumDisplayFrames(TimeWindowMs, View.SampleRate);
		const int32 ChannelIndex = WaveformUtils::GetChannelIndex(Channel, View.NumDimensions);
		const FAudioToolkitWaveformSpan Span = WaveformUtils::SelectSpan(View, ChannelIndex, NumDisplayFrames, TriggerMode, TriggerThreshold);

		WaveformUtils::BuildPoints(View, ChannelIndex, Span, NumDisplayFrames, LocalSize, PointsToDraw);

		if (PointsToDraw.Num() >= 2)
		{
			FSlateDrawElement::MakeLines(
				OutDrawElements,
				WaveformLayerId,
				InAllottedGeometry.ToPaintGeometry(),
				PointsToDraw,
				DrawEffects,
				LineColor,
				true,
				Settings.LineThickness.Get()
			);
		}

		return WaveformLayerId + 1;
	}
}

#undef LOCTEXT_NAMESPACE
