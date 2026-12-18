// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SAudioToolkitFillWidget.h"

#include "Utils/AudioToolkitFillPainter.h"
#include "Utils/AudioToolkitMenuEntryHelpers.h"
#include "WidgetInterfaces/IAudioToolkitProceduralFill.h"

#define LOCTEXT_NAMESPACE "AudioToolkitFillWidget"

namespace UE::Audio::WidgetToolkit
{
	SAudioToolkitFillWidget::SAudioToolkitFillWidget()  = default;
	SAudioToolkitFillWidget::~SAudioToolkitFillWidget() = default;

	void SAudioToolkitFillWidget::Construct(const FArguments& InArgs)
	{
		Settings.FillPainterSettings.bShowFill = InArgs._ShowFill;
		Settings.FillPainterSettings.FillMode = InArgs._FillMode;
		Settings.FillPainterSettings.Color = InArgs._Color;
		Settings.FillPainterSettings.GradientStops = InArgs._GradientStops;
		Settings.FillPainterSettings.Brush = InArgs._Brush;
		Settings.FillPainterSettings.GradientMode = InArgs._GradientMode;
		Settings.FillPainterSettings.GradientEndpoint = InArgs._GradientEndpoint;
		Settings.FillAmount = InArgs._FillAmount;
		Settings.FillOrientation = InArgs._FillOrientation;
		Settings.CornerRadius = InArgs._CornerRadius;
		OnContextMenuEditFinished = InArgs._OnContextMenuEditFinished;

		// Stops passed by value are sorted here. Bound getters are responsible for their own ordering.
		if (Settings.FillPainterSettings.GradientStops.IsSet() && !Settings.FillPainterSettings.GradientStops.IsBound())
		{
			TArray<FAudioWidgetToolkitGradientStop> SortedStops = Settings.FillPainterSettings.GradientStops.Get();
			FillPainterSettingsUtils::SortGradientStops(SortedStops);

			Settings.FillPainterSettings.GradientStops = MoveTemp(SortedStops);
		}

		// A bound color is not editable from the context menu, so only an unbound one needs a reset color.
		if (!Settings.FillPainterSettings.Color.IsBound())
		{
			AuthoredColor = GetColor();
		}
	}

	void SAudioToolkitFillWidget::SetSettings(const FAudioToolkitFillWidgetSettings& InSettings)
	{
		if (!Settings.FillAmount.IsBound())
		{
			Settings.FillAmount = FMath::Clamp(InSettings.FillAmount, 0.0f, 1.0f);
		}

		if (!Settings.FillOrientation.IsBound())
		{
			Settings.FillOrientation = InSettings.FillOrientation;
		}

		if (!Settings.CornerRadius.IsBound())
		{
			Settings.CornerRadius = FMath::Max(InSettings.CornerRadius, 0.0f);
		}

		SetFillPainterSettings(InSettings.FillPainterSettings);
	}

	void SAudioToolkitFillWidget::SetFillPainterSettings(const FAudioToolkitFillPainterSettings& InFillPainterSettings)
	{
		Settings.FillPainterSettings.SetFrom(InFillPainterSettings);

		if (!Settings.FillPainterSettings.Color.IsBound())
		{
			AuthoredColor = GetColor();
		}

		UpdateProceduralTimer();

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitFillWidget::SetResetSettings(const FAudioToolkitFillWidgetSettings& InResetSettings)
	{
		ResetColor = InResetSettings.FillPainterSettings.Color;
	}

	void SAudioToolkitFillWidget::AddContextMenuEntries(FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout)
	{
		// The color is only editable while it is actually painted as a plain solid fill.
		const bool bColorEditable = IsShowingFill() && GetFillMode() == EAudioWidgetToolkitFillMode::Solid && !Settings.FillPainterSettings.Color.IsBound();

		if (!bColorEditable)
		{
			return;
		}

		MenuEntryHelpers::AddColorMenuEntry(
			MenuEntryHelpers::FAudioToolkitColorMenuEntryParams{
				.Label               = LOCTEXT("BackgroundColorLabel", "Background Color"),
				.Color               = TAttribute<FLinearColor>::CreateSP(this, &SAudioToolkitFillWidget::GetColor),
				.OnColorCommitted    = FOnLinearColorValueChanged::CreateSP(this, &SAudioToolkitFillWidget::HandleColorChanged),
				.OnColorEditFinished = OnContextMenuEditFinished,
				.ResetColor          = MenuEntryHelpers::MakeResetValue<FLinearColor>(this, [this]() { return ResetColor.Get(AuthoredColor); }) },
			AsShared(),
			OutMenuBuilder,
			InLayout);
	}

	void SAudioToolkitFillWidget::HandleColorChanged(const FLinearColor InNewColor)
	{
		SetColor(InNewColor);
	}

	void SAudioToolkitFillWidget::SetColor(const FLinearColor& InColor)
	{
		if (Settings.FillPainterSettings.Color.IsBound())
		{
			return;
		}

		Settings.FillPainterSettings.Color = InColor;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitFillWidget::SetFillAmount(const float InFillAmount)
	{
		const float ClampedFillAmount = FMath::Clamp(InFillAmount, 0.0f, 1.0f);

		if (Settings.FillAmount.IsBound() || Settings.FillAmount.Get() == ClampedFillAmount)
		{
			return;
		}

		Settings.FillAmount = ClampedFillAmount;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitFillWidget::SetFillStart(const float InFillStart)
	{
		const float ClampedFillStart = FMath::Clamp(InFillStart, 0.0f, 1.0f);

		if (FillStart == ClampedFillStart)
		{
			return;
		}

		FillStart = ClampedFillStart;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitFillWidget::SetFillOrientation(const EOrientation InFillOrientation)
	{
		if (Settings.FillOrientation.IsBound() || Settings.FillOrientation.Get() == InFillOrientation)
		{
			return;
		}

		Settings.FillOrientation = TEnumAsByte<EOrientation>(InFillOrientation);

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitFillWidget::SetCornerRadius(const float InCornerRadius)
	{
		const float ClampedCornerRadius = FMath::Max(InCornerRadius, 0.0f);

		if (Settings.CornerRadius.IsBound() || Settings.CornerRadius.Get() == ClampedCornerRadius)
		{
			return;
		}

		Settings.CornerRadius = ClampedCornerRadius;

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	void SAudioToolkitFillWidget::SetAnimatedFill(const bool bInAnimatedFill)
	{
		if (bAnimatedFill == bInAnimatedFill)
		{
			return;
		}

		bAnimatedFill = bInAnimatedFill;

		Invalidate(EInvalidateWidgetReason::PaintAndVolatility);
	}

	void SAudioToolkitFillWidget::SetProceduralFill(const TSharedPtr<IAudioToolkitProceduralFill>& InProceduralFill)
	{
		if (ProceduralFill == InProceduralFill)
		{
			return;
		}

		ProceduralFill = InProceduralFill;

		UpdateProceduralTimer();

		Invalidate(EInvalidateWidgetReason::Paint);
	}

	FLinearColor SAudioToolkitFillWidget::GetColor() const
	{
		return Settings.FillPainterSettings.Color.Get(FLinearColor::White);
	}

	EAudioWidgetToolkitFillMode SAudioToolkitFillWidget::GetFillMode() const
	{
		return Settings.FillPainterSettings.FillMode.Get();
	}

	bool SAudioToolkitFillWidget::IsShowingFill() const
	{
		return Settings.FillPainterSettings.bShowFill.Get();
	}

	FVector2D SAudioToolkitFillWidget::ComputeDesiredSize(float InLayoutScaleMultiplier) const
	{
		// The widget sizes purely from its parent slot.
		return FVector2D::ZeroVector;
	}

	bool SAudioToolkitFillWidget::ComputeVolatility() const
	{
		return SLeafWidget::ComputeVolatility()
			|| Settings.FillPainterSettings.bShowFill.IsBound()
			|| Settings.FillPainterSettings.FillMode.IsBound()
			|| Settings.FillPainterSettings.Color.IsBound()
			|| Settings.FillPainterSettings.GradientStops.IsBound()
			|| Settings.FillPainterSettings.GradientMode.IsBound()
			|| Settings.FillPainterSettings.GradientEndpoint.IsBound()
			|| Settings.FillAmount.IsBound()
			|| Settings.FillOrientation.IsBound()
			|| Settings.CornerRadius.IsBound()
			|| bAnimatedFill;
	}

	int32 SAudioToolkitFillWidget::OnPaint(const FPaintArgs& InArgs, const FGeometry& InAllottedGeometry, const FSlateRect& InCullingRect, FSlateWindowElementList& OutDrawElements, int32 InLayerId, const FWidgetStyle& InWidgetStyle, bool bInParentEnabled) const
	{
		if (!Settings.FillPainterSettings.bShowFill.Get())
		{
			return InLayerId;
		}

		if (Settings.FillPainterSettings.FillMode.Get() == EAudioWidgetToolkitFillMode::Procedural)
		{
			// The timer has no geometry, so capture the pixel size here for UpdateProceduralTexture.
			// Scaled by the geometry's accumulated scale so the texture matches physical pixels under DPI scaling.
			const FVector2f PixelSize = InAllottedGeometry.GetLocalSize() * InAllottedGeometry.Scale;
			CachedPixelSize = FIntPoint(FMath::Max(1, FMath::RoundToInt(PixelSize.X)), FMath::Max(1, FMath::RoundToInt(PixelSize.Y)));
		}

		FAudioToolkitFillPaintParams FillParams;
		FillParams.ProceduralViewport = ProceduralFill.IsValid() ? ProceduralFill->GetViewport() : nullptr;
		FillParams.FillAmount         = Settings.FillAmount.Get();
		FillParams.FillStart          = FillStart;
		FillParams.FillOrientation    = Settings.FillOrientation.Get();
		FillParams.CornerRadius       = Settings.CornerRadius.Get();
		FillParams.WidgetStyleTint    = InWidgetStyle.GetColorAndOpacityTint();
		FillParams.DrawEffects        = ShouldBeEnabled(bInParentEnabled) ? ESlateDrawEffect::None : ESlateDrawEffect::DisabledEffect;

		return FillPainter::PaintFill(OutDrawElements, InLayerId, InAllottedGeometry, Settings.FillPainterSettings, FillParams);
	}

	bool SAudioToolkitFillWidget::ShouldRunProceduralTimer() const
	{
		// A bound ShowFill can flip without any setter call, so the timer stays registered and idles while it reads false.
		const bool bShowable = Settings.FillPainterSettings.bShowFill.IsBound() || Settings.FillPainterSettings.bShowFill.Get();

		// Likewise, a bound FillMode keeps the timer registered and idles while it reads another mode.
		const bool bProceduralMode = Settings.FillPainterSettings.FillMode.IsBound() || Settings.FillPainterSettings.FillMode.Get() == EAudioWidgetToolkitFillMode::Procedural;

		return bShowable && bProceduralMode && ProceduralFill.IsValid();
	}

	void SAudioToolkitFillWidget::UpdateProceduralTimer()
	{
		if (ShouldRunProceduralTimer())
		{
			StartProceduralTimer();
		}
		else
		{
			StopProceduralTimer();
		}
	}

	void SAudioToolkitFillWidget::StartProceduralTimer()
	{
		if (ProceduralTimerHandle.IsValid())
		{
			return;
		}

		// 0.0f ticks every frame and keeps Slate rendering continuously (no idle throttle), so the fill animates smoothly.
		ProceduralTimerHandle = RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateSP(this, &SAudioToolkitFillWidget::UpdateProceduralTexture));
	}

	void SAudioToolkitFillWidget::StopProceduralTimer()
	{
		if (ProceduralTimerHandle.IsValid())
		{
			UnRegisterActiveTimer(ProceduralTimerHandle.ToSharedRef());
			ProceduralTimerHandle.Reset();
		}
	}

	EActiveTimerReturnType SAudioToolkitFillWidget::UpdateProceduralTexture(const double InCurrentTime, const float InDeltaTime)
	{
		if (!ShouldRunProceduralTimer())
		{
			// Clear the handle so StartProceduralTimer can re-register; a stale handle would block it forever.
			ProceduralTimerHandle.Reset();

			return EActiveTimerReturnType::Stop;
		}

		// A bound ShowFill reading false is temporary; keep ticking so the fill resumes when it flips back.
		// The same holds for a bound FillMode reading another mode.
		if (!Settings.FillPainterSettings.bShowFill.Get() || Settings.FillPainterSettings.FillMode.Get() != EAudioWidgetToolkitFillMode::Procedural)
		{
			return EActiveTimerReturnType::Continue;
		}

		// Timers run before the first paint has cached a pixel size; a zero extent would create zero-sized resources.
		if (CachedPixelSize.X <= 0 || CachedPixelSize.Y <= 0)
		{
			return EActiveTimerReturnType::Continue;
		}

		ProceduralFill->Update(CachedPixelSize, InCurrentTime);

		Invalidate(EInvalidateWidgetReason::Paint);

		return EActiveTimerReturnType::Continue;
	}
}

#undef LOCTEXT_NAMESPACE
