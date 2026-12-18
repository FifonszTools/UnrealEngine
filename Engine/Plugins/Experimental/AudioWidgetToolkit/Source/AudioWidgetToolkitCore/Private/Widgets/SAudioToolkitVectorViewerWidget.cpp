// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SAudioToolkitVectorViewerWidget.h"

#include "Rendering/DrawElements.h"
#include "Utils/AudioToolkitMenuEntryHelpers.h"

#define LOCTEXT_NAMESPACE "AudioToolkitVectorViewerWidget"

namespace UE::Audio::WidgetToolkit
{
	namespace AudioToolkitVectorViewerWidgetPrivate
	{
		// The maximum fraction of the display half-extent the trace can occupy at ScaleFactor 1.0.
		static constexpr float MaxSequenceHeightRatio = 0.95f;
	}

	void SAudioToolkitVectorViewerWidget::Construct(const FArguments& InArgs)
	{
		Settings.LineColor = InArgs._LineColor;
		Settings.LineThickness = InArgs._LineThickness;
		Settings.DesiredSize = InArgs._DesiredSize;

		Settings.ScaleFactor = InArgs._ScaleFactor;

		OnContextMenuEditFinished = InArgs._OnContextMenuEditFinished;
	}

	void SAudioToolkitVectorViewerWidget::SetSettings(const FAudioToolkitVectorViewerWidgetSettings& InSettings)
	{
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
		
		if (!Settings.ScaleFactor.IsBound())
		{
			Settings.ScaleFactor = InSettings.ScaleFactor;
		}

		Invalidate(EInvalidateWidgetReason::Layout | EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitVectorViewerWidget::SetResetSettings(const FAudioToolkitVectorViewerWidgetSettings& InResetSettings)
	{
		ResetSettings = InResetSettings;
	}

	void SAudioToolkitVectorViewerWidget::AddContextMenuEntries(FMenuBuilder& OutMenuBuilder)
	{
		using namespace MenuEntryHelpers;

		if (!Settings.LineColor.IsBound())
		{
			AddColorMenuEntry(
				FAudioToolkitColorMenuEntryParams{
					.Label               = LOCTEXT("LineColorLabel", "Line Color"),
					.Color               = TAttribute<FLinearColor>::CreateSP(this, &SAudioToolkitVectorViewerWidget::GetLineLinearColor),
					.OnColorCommitted    = FOnLinearColorValueChanged::CreateSP(this, &SAudioToolkitVectorViewerWidget::HandleLineColorChanged),
					.OnColorEditFinished = OnContextMenuEditFinished,
					.ResetColor          = TOptional<FLinearColor>(ResetSettings.LineColor.GetSpecifiedColor()) },
				AsShared(),
				OutMenuBuilder);
		}

		if (!Settings.LineThickness.IsBound())
		{
			FAudioToolkitSpinBoxMenuEntryParams SpinBoxParams;
			SpinBoxParams.Label = LOCTEXT("LineThicknessLabel", "Line Thickness");
			SpinBoxParams.MinValue = 0.1f;
			SpinBoxParams.MaxValue = 10.0f;
			SpinBoxParams.Delta = 0.1f;
			SpinBoxParams.FractionalDigits = 1;
			SpinBoxParams.Value = Settings.LineThickness.Get();
			SpinBoxParams.OnValueChanged = SSpinBox<float>::FOnValueChanged::CreateSP(this, &SAudioToolkitVectorViewerWidget::HandleLineThicknessChanged);
			SpinBoxParams.ResetValue = TOptional<float>(ResetSettings.LineThickness);
			SpinBoxParams.OnEditFinished = OnContextMenuEditFinished;

			AddSpinBoxMenuEntry(SpinBoxParams, OutMenuBuilder);
		}

		if (!Settings.ScaleFactor.IsBound())
		{
			FAudioToolkitSpinBoxMenuEntryParams SpinBoxParams;
			SpinBoxParams.Label = LOCTEXT("ScaleLabel", "Scale");
			SpinBoxParams.MinValue = 0.0f;
			SpinBoxParams.MaxValue = 1.0f;
			SpinBoxParams.Delta = 0.01f;
			SpinBoxParams.FractionalDigits = 2;
			SpinBoxParams.Value = Settings.ScaleFactor.Get();
			SpinBoxParams.OnValueChanged = SSpinBox<float>::FOnValueChanged::CreateSP(this, &SAudioToolkitVectorViewerWidget::HandleScaleChanged);
			SpinBoxParams.ResetValue = TOptional<float>(ResetSettings.ScaleFactor);
			SpinBoxParams.OnEditFinished = OnContextMenuEditFinished;

			AddSpinBoxMenuEntry(SpinBoxParams, OutMenuBuilder);
		}
	}

	void SAudioToolkitVectorViewerWidget::HandleLineColorChanged(const FLinearColor InNewColor)
	{
		// A reset commits the reset color resolved; restoring the reset FSlateColor keeps its theme or foreground rule.
		Settings.LineColor = InNewColor == ResetSettings.LineColor.GetSpecifiedColor() ? ResetSettings.LineColor : FSlateColor(InNewColor);

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitVectorViewerWidget::HandleLineThicknessChanged(const float InNewValue)
	{
		Settings.LineThickness = InNewValue;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitVectorViewerWidget::HandleScaleChanged(const float InNewValue)
	{
		Settings.ScaleFactor = InNewValue;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	FSlateColor SAudioToolkitVectorViewerWidget::GetLineColor() const
	{
		return Settings.LineColor.Get();
	}

	FLinearColor SAudioToolkitVectorViewerWidget::GetLineLinearColor() const
	{
		return Settings.LineColor.Get().GetSpecifiedColor();
	}

	float SAudioToolkitVectorViewerWidget::GetLineThickness() const
	{
		return Settings.LineThickness.Get();
	}

	float SAudioToolkitVectorViewerWidget::GetScaleFactor() const
	{
		return Settings.ScaleFactor.Get();
	}

	void SAudioToolkitVectorViewerWidget::SetData(const FAudioToolkitFixedSampledSequenceView& InData)
	{
		// Borrow the view directly; the provider owns a stable backing buffer, so no copy is needed (game thread only).
		View = InData;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	FVector2D SAudioToolkitVectorViewerWidget::ComputeDesiredSize(float InLayoutScaleMultiplier) const
	{
		return Settings.DesiredSize.Get();
	}

	bool SAudioToolkitVectorViewerWidget::ComputeVolatility() const
	{
		return SLeafWidget::ComputeVolatility()
			|| Settings.LineColor.IsBound()
			|| Settings.LineThickness.IsBound()
			|| Settings.DesiredSize.IsBound()
			|| Settings.ScaleFactor.IsBound();
	}

	int32 SAudioToolkitVectorViewerWidget::OnPaint(const FPaintArgs& InArgs, const FGeometry& InAllottedGeometry, const FSlateRect& InCullingRect, FSlateWindowElementList& OutDrawElements, int32 InLayerId, const FWidgetStyle& InWidgetStyle, bool bInParentEnabled) const
	{
		const FVector2D LocalSize(InAllottedGeometry.GetLocalSize());

		// Trace
		const int32 NumChannels = static_cast<int32>(View.NumDimensions);
		const int32 NumSamples = View.SampleData.Num();

		if (NumChannels > 0 && NumSamples > 0)
		{
			PointsToDraw.Reset(NumSamples / NumChannels);

			const float FinalScaleFactor = FMath::Clamp(Settings.ScaleFactor.Get(), 0.0f, 1.0f) * AudioToolkitVectorViewerWidgetPrivate::MaxSequenceHeightRatio * 0.5f;

			// Y is negated so positive amplitudes point up in screen space; origin centered.
			const FScale2D Scale(LocalSize * FVector2D(FinalScaleFactor, -FinalScaleFactor));
			const FVector2D Translation(LocalSize.X * 0.5, LocalSize.Y * 0.5);

			const FTransform2D PointsTransform(Scale, Translation);

			if (NumChannels == 1)
			{
				for (int32 Index = 0; Index < NumSamples; ++Index)
				{
					PointsToDraw.Add(FVector2f(PointsTransform.TransformPoint(FVector2D(View.SampleData[Index], 0.0))));
				}
			}
			else
			{
				// For more than 2 channels it only takes the first 2 channels of audio data.
				for (int32 Index = 0; Index <= (NumSamples - NumChannels); Index += NumChannels)
				{
					PointsToDraw.Add(FVector2f(PointsTransform.TransformPoint(FVector2D(View.SampleData[Index], View.SampleData[Index + 1]))));
				}
			}

			const ESlateDrawEffect DrawEffects = ShouldBeEnabled(bInParentEnabled) ? ESlateDrawEffect::None : ESlateDrawEffect::DisabledEffect;

			FSlateDrawElement::MakeLines(
				OutDrawElements,
				InLayerId,
				InAllottedGeometry.ToPaintGeometry(),
				PointsToDraw,
				DrawEffects,
				InWidgetStyle.GetColorAndOpacityTint() * Settings.LineColor.Get().GetColor(InWidgetStyle),
				true,
				Settings.LineThickness.Get()
			);
		}

		++InLayerId;

		return InLayerId;
	}
}

#undef LOCTEXT_NAMESPACE
