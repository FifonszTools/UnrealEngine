// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SAudioToolkitAxisGridWidget.h"

#include "Rendering/DrawElements.h"
#include "Utils/AudioToolkitMenuEntryHelpers.h"

#define LOCTEXT_NAMESPACE "AudioToolkitAxisGridWidget"

namespace UE::Audio::WidgetToolkit
{
	namespace AudioToolkitAxisGridWidgetPrivate
	{
		// Minor lines closer than this, in slate units, are left out; denser ones only brighten the grid.
		constexpr float MinMinorLineSpacing = 3.0f;

		// Returns the normalized positions (0..1, excluding the edges) of the division lines.
		TArray<float> GenerateDivisionRatios(const EAudioToolkitGridDivideMode InDivideMode, const int32 InNumDivisions)
		{
			// Clamp to [1,8] here too: the settings ClampMax metadata only bounds the editor spinbox, not Blueprint/C++ callers.
			const int32 ClampedDivisions = FMath::Clamp(InNumDivisions, 1, 8);

			int32 NumSegments = ClampedDivisions;

			if (InDivideMode == EAudioToolkitGridDivideMode::MidSplit)
			{
				NumSegments = 1 << ClampedDivisions;
			}

			TArray<float> Ratios;
			Ratios.Reserve(NumSegments - 1);

			for (int32 Index = 1; Index < NumSegments; ++Index)
			{
				Ratios.Add(static_cast<float>(Index) / static_cast<float>(NumSegments));
			}

			return Ratios;
		}
	}

	void SAudioToolkitAxisGridWidget::Construct(const FArguments& InArgs)
	{
		Settings.GridColor = InArgs._GridColor;
		Settings.GridThickness = InArgs._GridThickness;
		Settings.DesiredSize = InArgs._DesiredSize;

		Settings.Orientation = InArgs._Orientation;
		Settings.DivideMode = InArgs._DivideMode;
		Settings.NumDivisions = InArgs._NumDivisions;
		Settings.MinorGridColor = InArgs._MinorGridColor;
		Settings.NumMinorDivisions = InArgs._NumMinorDivisions;

		AuthoredGridColor = Settings.GridColor.Get();
		AuthoredGridThickness = GetGridThickness();

		OnContextMenuEditFinished = InArgs._OnContextMenuEditFinished;

		RebuildDivisionRatios();
	}

	void SAudioToolkitAxisGridWidget::SetSettings(const FAudioToolkitAxisGridWidgetSettings& InSettings)
	{
		if (!Settings.GridColor.IsBound())
		{
			Settings.GridColor = InSettings.GridColor;
			AuthoredGridColor = InSettings.GridColor;
		}

		if (!Settings.GridThickness.IsBound())
		{
			Settings.GridThickness = InSettings.GridThickness;
			AuthoredGridThickness = InSettings.GridThickness;
		}
		
		if (!Settings.DesiredSize.IsBound())
		{
			Settings.DesiredSize = InSettings.DesiredSize;
		}

		if (!Settings.Orientation.IsBound())
		{
			Settings.Orientation = InSettings.Orientation;
		}

		if (!Settings.MinorGridColor.IsBound())
		{
			Settings.MinorGridColor = InSettings.MinorGridColor;
		}

		Settings.DivideMode = InSettings.DivideMode;
		Settings.NumDivisions = InSettings.NumDivisions;
		Settings.NumMinorDivisions = InSettings.NumMinorDivisions;

		RebuildDivisionRatios();

		Invalidate(EInvalidateWidgetReason::Layout | EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitAxisGridWidget::SetResetSettings(const FAudioToolkitAxisGridWidgetSettings& InResetSettings)
	{
		ResetSettings = InResetSettings;
	}

	void SAudioToolkitAxisGridWidget::AddContextMenuEntries(FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout)
	{
		using namespace MenuEntryHelpers;

		if (!Settings.GridColor.IsBound())
		{
			AddColorMenuEntry(
				FAudioToolkitColorMenuEntryParams{
					.Label               = LOCTEXT("GridColorLabel", "Grid Color"),
					.Color               = TAttribute<FLinearColor>::CreateSP(this, &SAudioToolkitAxisGridWidget::GetGridLinearColor),
					.OnColorCommitted    = FOnLinearColorValueChanged::CreateSP(this, &SAudioToolkitAxisGridWidget::HandleGridColorChanged),
					.OnColorEditFinished = OnContextMenuEditFinished,
					.ResetColor          = MakeResetValue<FLinearColor>(this, [this]() { return GetResetGridColor().GetSpecifiedColor(); }) },
				AsShared(),
				OutMenuBuilder,
				InLayout);
		}

		if (!Settings.GridThickness.IsBound())
		{
			FAudioToolkitSpinBoxMenuEntryParams SpinBoxParams;
			SpinBoxParams.Label = LOCTEXT("GridThicknessLabel", "Grid Thickness");
			// Lines draw a whole number of pixels thick, so the row steps in pixels.
			SpinBoxParams.MinValue = 1.0f;
			SpinBoxParams.MaxValue = 10.0f;
			SpinBoxParams.Delta = 1.0f;
			SpinBoxParams.FractionalDigits = 0;
			SpinBoxParams.Value = TAttribute<float>::CreateSP(this, &SAudioToolkitAxisGridWidget::GetGridThickness);
			SpinBoxParams.OnValueChanged = SSpinBox<float>::FOnValueChanged::CreateSP(this, &SAudioToolkitAxisGridWidget::HandleGridThicknessChanged);
			SpinBoxParams.ResetValue = MakeResetValue<float>(this, [this]() { return GetResetGridThickness(); });
			SpinBoxParams.OnEditFinished = OnContextMenuEditFinished;

			AddSpinBoxMenuEntry(SpinBoxParams, OutMenuBuilder, InLayout);
		}
	}

	FSlateColor SAudioToolkitAxisGridWidget::GetGridColor() const
	{
		return Settings.GridColor.Get();
	}

	float SAudioToolkitAxisGridWidget::GetGridThickness() const
	{
		return Settings.GridThickness.Get();
	}

	void SAudioToolkitAxisGridWidget::SetLineSource(FAudioToolkitGridLineSource InLineSource)
	{
		LineSource = MoveTemp(InLineSource);

		Invalidate(EInvalidateWidgetReason::Paint | EInvalidateWidgetReason::Volatility);
	}

	void SAudioToolkitAxisGridWidget::HandleGridColorChanged(const FLinearColor InNewColor)
	{
		// A reset commits the reset color resolved; restoring the reset FSlateColor keeps its theme or foreground rule.
		const FSlateColor ResetGridColor = GetResetGridColor();
		Settings.GridColor = InNewColor == ResetGridColor.GetSpecifiedColor() ? ResetGridColor : FSlateColor(InNewColor);

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitAxisGridWidget::HandleGridThicknessChanged(const float InNewValue)
	{
		Settings.GridThickness = InNewValue;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	FLinearColor SAudioToolkitAxisGridWidget::GetGridLinearColor() const
	{
		return Settings.GridColor.Get().GetSpecifiedColor();
	}

	FSlateColor SAudioToolkitAxisGridWidget::GetResetGridColor() const
	{
		return ResetSettings.IsSet() ? ResetSettings->GridColor : AuthoredGridColor;
	}

	float SAudioToolkitAxisGridWidget::GetResetGridThickness() const
	{
		return ResetSettings.IsSet() ? ResetSettings->GridThickness : AuthoredGridThickness;
	}

	void SAudioToolkitAxisGridWidget::RebuildDivisionRatios()
	{
		DivisionRatios = AudioToolkitAxisGridWidgetPrivate::GenerateDivisionRatios(Settings.DivideMode, Settings.NumDivisions);
	}

	FVector2D SAudioToolkitAxisGridWidget::ComputeDesiredSize(float InLayoutScaleMultiplier) const
	{
		return Settings.DesiredSize.Get();
	}

	bool SAudioToolkitAxisGridWidget::ComputeVolatility() const
	{
		return SLeafWidget::ComputeVolatility()
			|| Settings.GridColor.IsBound()
			|| Settings.GridThickness.IsBound()
			|| Settings.DesiredSize.IsBound()
			|| Settings.Orientation.IsBound()
			|| Settings.MinorGridColor.IsBound()
			// A line source can follow state the grid cannot see, such as a ruler's hashes.
			|| static_cast<bool>(LineSource);
	}

	int32 SAudioToolkitAxisGridWidget::OnPaint(const FPaintArgs& InArgs, const FGeometry& InAllottedGeometry, const FSlateRect& InCullingRect, FSlateWindowElementList& OutDrawElements, int32 InLayerId, const FWidgetStyle& InWidgetStyle, bool bInParentEnabled) const
	{
		const FVector2f LocalSize = FVector2f(InAllottedGeometry.GetLocalSize());
		const ESlateDrawEffect DrawEffects = ShouldBeEnabled(bInParentEnabled) ? ESlateDrawEffect::None : ESlateDrawEffect::DisabledEffect;
		const bool bHorizontal = Settings.Orientation.Get() == Orient_Horizontal;

		const float Length = bHorizontal ? LocalSize.X : LocalSize.Y;
		const TArray<float>* MajorRatios = &DivisionRatios;

		if (LineSource)
		{
			SourceRatios.Reset();
			LineSource(Length, SourceRatios);

			// Lines outside the widget are not drawn, and a non-finite ratio would run the minor lines' steps unbounded.
			SourceRatios.RemoveAllSwap([](const float InRatio) { return !FMath::IsFinite(InRatio) || InRatio < 0.0f || InRatio > 1.0f; });
			SourceRatios.Sort();

			MajorRatios = &SourceRatios;
		}

		const float MinMinorGap = Length > 0.0f ? AudioToolkitAxisGridWidgetPrivate::MinMinorLineSpacing / Length : 1.0f;
		AxisGridUtils::BuildMinorRatios(*MajorRatios, Settings.NumMinorDivisions, MinMinorGap, MinorRatios);

		// Minor lines first, so the major lines draw over them.
		DrawLines(MinorRatios, InAllottedGeometry, OutDrawElements, InLayerId, DrawEffects, InWidgetStyle.GetColorAndOpacityTint() * Settings.MinorGridColor.Get().GetColor(InWidgetStyle));
		DrawLines(*MajorRatios, InAllottedGeometry, OutDrawElements, InLayerId, DrawEffects, InWidgetStyle.GetColorAndOpacityTint() * Settings.GridColor.Get().GetColor(InWidgetStyle));

		return InLayerId;
	}

	void SAudioToolkitAxisGridWidget::DrawLines(const TArray<float>& InRatios, const FGeometry& InAllottedGeometry, FSlateWindowElementList& OutDrawElements, int32 InLayerId, ESlateDrawEffect InDrawEffects, const FLinearColor& InColor) const
	{
		const FVector2f LocalSize = FVector2f(InAllottedGeometry.GetLocalSize());
		const bool bHorizontal = Settings.Orientation.Get() == Orient_Horizontal;

		// Line thickness is in screen pixels, so lines keep their width at any DPI scale. Without anti-aliasing the edges snap
		// to pixels, so a fractional thickness would draw some lines one pixel wider than others, or not at all; a whole
		// number of pixels, at least one, keeps every line the same width.
		const float PixelThickness = FMath::Max(FMath::RoundToFloat(Settings.GridThickness.Get()), 1.0f);

		LinePoints.SetNum(2);

		for (const float Ratio : InRatios)
		{
			if (bHorizontal)
			{
				const float X = LocalSize.X * Ratio;
				LinePoints[0] = FVector2f(X, 0.0f);
				LinePoints[1] = FVector2f(X, LocalSize.Y);
			}
			else
			{
				const float Y = LocalSize.Y * Ratio;
				LinePoints[0] = FVector2f(0.0f, Y);
				LinePoints[1] = FVector2f(LocalSize.X, Y);
			}

			// Axis-aligned lines stay crisp without anti-aliasing, which would blur a thin line over two pixels.
			FSlateDrawElement::MakeLines(
				OutDrawElements,
				InLayerId,
				InAllottedGeometry.ToPaintGeometry(),
				LinePoints,
				InDrawEffects,
				InColor,
				false,
				PixelThickness
			);
		}
	}
}

#undef LOCTEXT_NAMESPACE
