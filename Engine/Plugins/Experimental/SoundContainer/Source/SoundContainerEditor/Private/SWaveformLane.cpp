// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "SWaveformLane.h"

#include "Fonts/FontMeasure.h"
#include "Fonts/SlateFontInfo.h"
#include "Framework/Application/SlateApplication.h"
#include "GenericPlatform/ICursor.h"
#include "Input/CursorReply.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Layout/SlateRect.h"
#include "Math/UnrealMathUtility.h"
#include "Rendering/DrawElements.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "Styling/WidgetStyle.h"
#include "Templates/Tuple.h"

namespace UE::SoundContainer::Editor
{
	namespace WaveformLanePrivate
	{
		constexpr float LabelInset = 4.0f;
		constexpr float MinBarHeight = 1.0f;
		constexpr float TimeRowHeight = 16.0f;
		constexpr float TimeRowTopPadding = 2.0f;
		constexpr float ValueLabelTop = 2.0f;
		constexpr float WaveTopPadding = 4.0f;

		// Bars sit at least one unit apart, so the bar count OnPaint fits and the spacing DrawWaveform places them at
		// agree for any style.
		float GetBarPitch(const FWaveformLaneStyle& Style)
		{
			return FMath::Max(1.0f, Style.BarWidth + Style.BarGap);
		}

		// Full scale fills this much of a band, so the loudest peaks stay clear of the value labels.
		constexpr float PeakHeightFraction = 0.9f;

		constexpr float EnvelopeThickness = 1.25f;

		// Local units either side of a window bound's bar, and across each axis of a box's center, that grab it (see
		// FindWaveformLaneHandleAt).
		constexpr float HandleReach = 5.0f;

		// A box's side, as the mock draws it.
		constexpr float BoxSize = 9.0f;

		// The binding button beside a box, the icon on it, the space between a box, its button and its label, and the
		// label's inner margin.
		constexpr float BindButtonSize = 12.0f;
		constexpr float BindIconSize = 10.0f;
		constexpr float BoxSpacing = 3.0f;
		constexpr float HandleLabelMargin = 3.0f;

		constexpr EWaveformLaneHandle BoxHandles[] = { EWaveformLaneHandle::FadeIn, EWaveformLaneHandle::Level, EWaveformLaneHandle::FadeOut };

		bool IsBoxHandle(EWaveformLaneHandle Handle)
		{
			return Handle == EWaveformLaneHandle::FadeIn || Handle == EWaveformLaneHandle::Level || Handle == EWaveformLaneHandle::FadeOut;
		}
	} // namespace WaveformLanePrivate

	const FName FWaveformLaneStyle::TypeName(TEXT("FWaveformLaneStyle"));

	FWaveformLaneStyle::FWaveformLaneStyle()
		: BackgroundBrush(FLinearColor(FColor(0x0A, 0x0A, 0x0A)), 3.0f)
		, BarGap(1.0f)
		, BarWidth(2.0f)
		, BindButtonBrush(FLinearColor::White, 2.0f)
		, BindButtonColor(FLinearColor(FColor(0x33, 0x33, 0x33)))
		, BindIconColor(FLinearColor(FColor(0xC0, 0xC0, 0xC0)))
		, BoundColor(FLinearColor(FColor(0x00, 0x70, 0xE0)))
		, BoundIconColor(FLinearColor::White)
		, CenterLineColor(FLinearColor(FColor(0x22, 0x22, 0x22)))
		, ClipColor(FLinearColor(FColor(0xEA, 0xB3, 0x08)))
		, EnvelopeColor(FLinearColor(FColor(0xFF, 0xB8, 0x00)).CopyWithNewOpacity(0.9f))
		, HandleBrush(FLinearColor::White, 2.0f, FLinearColor(FColor(0x0A, 0x0A, 0x0A)), 1.0f)
		, HandleColor(FLinearColor(FColor(0x4A, 0x90, 0xD9)))
		, HandleLabelBrush(FLinearColor(FColor(0x0A, 0x0A, 0x0A)).CopyWithNewOpacity(0.8f), 2.0f)
		, HandleLabelColor(FLinearColor(FColor(0xA0, 0xA0, 0xA0)))
		, HandleLabelFont(FCoreStyle::GetDefaultFontStyle("Regular", 7))
		, PlayheadColor(FLinearColor::White)
		, TimeTextColor(FLinearColor(FColor(0x55, 0x55, 0x55)))
		, TimeTextFont(FCoreStyle::GetDefaultFontStyle("Regular", 7))
		, ValueTextColor(FLinearColor(FColor(0x44, 0x44, 0x44)))
		, ValueTextFont(FCoreStyle::GetDefaultFontStyle("Mono", 7))
		, WaveformColor(FLinearColor(FColor(0x4A, 0xDE, 0x80)))
		, WaveformOpacity(0.65f)
		, WindowDimColor(FLinearColor(0.0f, 0.0f, 0.0f, 0.6f))
		, WindowLineColor(FLinearColor(FColor(0x4A, 0x90, 0xD9)))
		, WindowLineThickness(2.0f)
	{
	}

	const FWaveformLaneStyle& FWaveformLaneStyle::GetDefault()
	{
		static FWaveformLaneStyle Default;
		return Default;
	}

	void FWaveformLaneStyle::GetResources(TArray<const FSlateBrush*>& OutBrushes) const
	{
		OutBrushes.Add(&BackgroundBrush);
		OutBrushes.Add(&BindButtonBrush);
		OutBrushes.Add(&HandleBrush);
		OutBrushes.Add(&HandleLabelBrush);
	}

	const FSlateBrush* GetBindButtonIcon(bool bIsBound)
	{
		return FAppStyle::Get().GetBrush(bIsBound ? "Icons.Link" : "Icons.Unlink");
	}

	SWaveformLane::~SWaveformLane()
	{
		// Slate does not report lost capture to a widget that is already gone, and the owner may rebuild this row
		// from the very value that a drag wrote, so the drag ends here.
		EndHandleDrag();
	}

	void SWaveformLane::Construct(const FArguments& InArgs)
	{
		bShowAxisLabels = InArgs._bShowAxisLabels;
		bShowEnvelope = InArgs._bShowEnvelope;
		bStackChannels = InArgs._bStackChannels;
		CanBindHandle = InArgs._CanBindHandle;
		GetHandleBindBlockedReason = InArgs._GetHandleBindBlockedReason;
		SetToolTipText(TAttribute<FText>::CreateSP(this, &SWaveformLane::GetBindButtonToolTip));
		Data = InArgs._Data;
		Envelope = InArgs._Envelope;
		IsWaveBound = InArgs._IsWaveBound;
		GetHandleLabel = InArgs._GetHandleLabel;
		IsHandleBound = InArgs._IsHandleBound;
		IsHandleEditable = InArgs._IsHandleEditable;
		LaneHeight = InArgs._LaneHeight;
		OnHandleBindRequested = InArgs._OnHandleBindRequested;
		OnHandleDragEnded = InArgs._OnHandleDragEnded;
		OnHandleDragged = InArgs._OnHandleDragged;
		PlayheadSeconds = InArgs._PlayheadSeconds;

		if (InArgs._Style)
		{
			Style = *InArgs._Style;
		}
		else if (const ISlateStyle* SoundContainerStyle = FSlateStyleRegistry::FindSlateStyle("SoundContainerStyle"))
		{
			Style = SoundContainerStyle->GetWidgetStyle<FWaveformLaneStyle>("SoundContainerEditor.WaveformLane");
		}
		else
		{
			Style = FWaveformLaneStyle::GetDefault();
		}
	}

	FVector2D SWaveformLane::ComputeDesiredSize(float) const
	{
		// Width is stretched by the parent container; only the height is meaningful here.
		return FVector2D(1.0f, LaneHeight);
	}

	int32 SWaveformLane::DrawBoxes(const FGeometry& WaveGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float DurationSeconds) const
	{
		using namespace WaveformLanePrivate;

		const FVector2f WaveSize(WaveGeometry.GetLocalSize());
		const FWaveformLaneEnvelope CurrentEnvelope = Envelope.Get(FWaveformLaneEnvelope());
		for (const EWaveformLaneHandle Handle : BoxHandles)
		{
			if (const TOptional<FVector2f> Center = GetWaveformLaneBoxCenter(Handle, CurrentEnvelope, DurationSeconds, WaveSize))
			{
				FSlateDrawElement::MakeBox(
					OutDrawElements,
					LayerId,
					WaveGeometry.ToPaintGeometry(FVector2f(BoxSize, BoxSize), FSlateLayoutTransform(Center.GetValue() - FVector2f(BoxSize * 0.5f))),
					&Style.HandleBrush,
					ESlateDrawEffect::None,
					IsBoxBound(Handle) ? Style.BoundColor : Style.HandleColor);
			}
		}

		// A hovered or bound box's button and label sit above every box.
		const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		for (const EWaveformLaneHandle Handle : BoxHandles)
		{
			const bool bBound = IsBoxBound(Handle);
			const TOptional<FSlateRect> ButtonRect = (HoveredBox.IsSet() && *HoveredBox == Handle) || bBound ? GetBindButtonRect(Handle, WaveSize, DurationSeconds) : TOptional<FSlateRect>();
			if (!ButtonRect.IsSet())
			{
				continue;
			}

			const FVector2f ButtonTopLeft(ButtonRect->Left, ButtonRect->Top);
			if (bBound || (CanBindHandle.IsBound() && CanBindHandle.Execute(Handle)))
			{
				// If the button takes no press, then it draws faded, as a disabled button does, and its tooltip says why.
				const FLinearColor ButtonOpacity(1.0f, 1.0f, 1.0f, !bBound && !GetBindBlockedReason(Handle).IsEmpty() ? 0.35f : 1.0f);
				FSlateDrawElement::MakeBox(
					OutDrawElements,
					LayerId + 3,
					WaveGeometry.ToPaintGeometry(FVector2f(BindButtonSize, BindButtonSize), FSlateLayoutTransform(ButtonTopLeft)),
					&Style.BindButtonBrush,
					ESlateDrawEffect::None,
					bBound ? Style.BoundColor : Style.BindButtonColor * ButtonOpacity);

				const float IconInset = 0.5f * (BindButtonSize - BindIconSize);
				FSlateDrawElement::MakeBox(
					OutDrawElements,
					LayerId + 4,
					WaveGeometry.ToPaintGeometry(FVector2f(BindIconSize, BindIconSize), FSlateLayoutTransform(ButtonTopLeft + FVector2f(IconInset))),
					GetBindButtonIcon(bBound),
					ESlateDrawEffect::None,
					bBound ? Style.BoundIconColor : Style.BindIconColor * ButtonOpacity);
			}

			const FText Label = GetHandleLabel.IsBound() ? GetHandleLabel.Execute(Handle) : FText::GetEmpty();
			if (Label.IsEmpty())
			{
				continue;
			}

			// Beside the button, away from the box, so a box near either end of the lane keeps its label on the lane. A name
			// longer than the room between the button and the lane's end is cut short, so it never covers the button or
			// spills over the knobs beside the lane, and a label with no room for even the cut goes undrawn.
			const bool bLabelOnRight = ButtonRect->Left > GetWaveformLaneBoxCenter(Handle, CurrentEnvelope, DurationSeconds, WaveSize)->X;
			const float LabelRoom = bLabelOnRight ? WaveSize.X - ButtonRect->Right - BoxSpacing : ButtonRect->Left - BoxSpacing;
			const float MaxTextWidth = LabelRoom - 2.0f * HandleLabelMargin;
			FString LabelString = Label.ToString();
			FVector2f TextSize(FontMeasure->Measure(LabelString, Style.HandleLabelFont));
			if (TextSize.X > MaxTextWidth)
			{
				const FString Ellipsis = TEXT("\u2026");
				const float EllipsisWidth = FontMeasure->Measure(Ellipsis, Style.HandleLabelFont).X;
				const int32 LastFitIndex = FontMeasure->FindLastWholeCharacterIndexBeforeOffset(LabelString, Style.HandleLabelFont, FMath::FloorToInt32(MaxTextWidth - EllipsisWidth));
				LabelString = LabelString.Left(FMath::Max(0, LastFitIndex + 1)) + Ellipsis;
				TextSize = FVector2f(FontMeasure->Measure(LabelString, Style.HandleLabelFont));
				if (TextSize.X > MaxTextWidth)
				{
					continue;
				}
			}

			const FVector2f LabelSize = TextSize + FVector2f(2.0f * HandleLabelMargin, 0.0f);
			const float LabelLeft = bLabelOnRight ? ButtonRect->Right + BoxSpacing : ButtonRect->Left - BoxSpacing - LabelSize.X;
			const FVector2f LabelTopLeft(LabelLeft, 0.5f * (ButtonRect->Top + ButtonRect->Bottom - LabelSize.Y));

			FSlateDrawElement::MakeBox(
				OutDrawElements,
				LayerId + 1,
				WaveGeometry.ToPaintGeometry(LabelSize, FSlateLayoutTransform(LabelTopLeft)),
				&Style.HandleLabelBrush,
				ESlateDrawEffect::None,
				Style.HandleLabelBrush.GetTint(FWidgetStyle()));

			FSlateDrawElement::MakeText(
				OutDrawElements,
				LayerId + 2,
				WaveGeometry.ToPaintGeometry(TextSize, FSlateLayoutTransform(LabelTopLeft + FVector2f(HandleLabelMargin, 0.0f))),
				LabelString,
				Style.HandleLabelFont,
				ESlateDrawEffect::None,
				bBound ? FLinearColor::White : Style.HandleLabelColor);
		}

		return LayerId + 4;
	}

	void SWaveformLane::DrawEnvelope(const FGeometry& WaveGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float DurationSeconds) const
	{
		using namespace WaveformLanePrivate;

		// If a binding supplies the wave, then the envelope draws in the bars' desaturated binding blue, as the level and fades
		// it shows are inherited from the binding's default rather than values of the card's own. Desaturate lerps the alpha
		// toward zero too, so the opacity is set after it.
		const FLinearColor LineColor = IsWaveBound.Get(false)
			? Style.BoundColor.Desaturate(0.5f).CopyWithNewOpacity(Style.EnvelopeColor.A)
			: Style.EnvelopeColor;

		// Each line on its own, so overlapping fades cross rather than join.
		const FVector2f LocalSize = WaveGeometry.GetLocalSize();
		for (const TArray<FVector2f>& Line : BuildWaveformEnvelopeOutline(Envelope.Get(FWaveformLaneEnvelope()), DurationSeconds))
		{
			TArray<FVector2f> LinePoints;
			LinePoints.Reserve(Line.Num());
			for (const FVector2f& Point : Line)
			{
				LinePoints.Add(FVector2f(Point.X / DurationSeconds * LocalSize.X, LocalSize.Y * GetWaveformLaneEnvelopeY(Point.Y)));
			}

			FSlateDrawElement::MakeLines(OutDrawElements, LayerId, WaveGeometry.ToPaintGeometry(), MoveTemp(LinePoints), ESlateDrawEffect::None, LineColor, true, EnvelopeThickness);
		}
	}

	void SWaveformLane::DrawPlayhead(const FGeometry& WaveGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float DurationSeconds) const
	{
		const TOptional<float> CurrentPlayheadSeconds = PlayheadSeconds.Get(TOptional<float>());
		if (!CurrentPlayheadSeconds.IsSet() || DurationSeconds <= 0.0f)
		{
			return;
		}

		const FVector2f LocalSize = WaveGeometry.GetLocalSize();
		const float X = FMath::Clamp(CurrentPlayheadSeconds.GetValue() / DurationSeconds, 0.0f, 1.0f) * LocalSize.X;

		TArray<FVector2f> LinePoints;
		LinePoints.SetNum(2);
		LinePoints[0] = FVector2f(X, 0.0f);
		LinePoints[1] = FVector2f(X, LocalSize.Y);

		FSlateDrawElement::MakeLines(OutDrawElements, LayerId, WaveGeometry.ToPaintGeometry(), LinePoints, ESlateDrawEffect::None, Style.PlayheadColor);
	}

	void SWaveformLane::DrawTimeLabels(const FGeometry& AllottedGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float DurationSeconds) const
	{
		using namespace WaveformLanePrivate;

		const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		const FVector2f LocalSize = AllottedGeometry.GetLocalSize();
		const float Y = LocalSize.Y - TimeRowHeight + TimeRowTopPadding;

		for (const float Fraction : { 0.0f, 0.5f, 1.0f })
		{
			const FString Label = FString::Printf(TEXT("%.2fs"), DurationSeconds * Fraction);
			const FVector2f LabelSize = FontMeasure->Measure(Label, Style.TimeTextFont);

			// Between left- and right-aligned, so the middle label centres and the ends stay inside the lane.
			const float X = FMath::Lerp(LabelInset, LocalSize.X - LabelInset - LabelSize.X, Fraction);

			FSlateDrawElement::MakeText(
				OutDrawElements,
				LayerId,
				AllottedGeometry.ToPaintGeometry(LabelSize, FSlateLayoutTransform(FVector2f(X, Y))),
				Label,
				Style.TimeTextFont,
				ESlateDrawEffect::None,
				Style.TimeTextColor);
		}
	}

	void SWaveformLane::DrawValueLabels(const FGeometry& AllottedGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float WaveBottom) const
	{
		using namespace WaveformLanePrivate;

		const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		const FString TopLabel(TEXT("1.0"));
		const FString BottomLabel(TEXT("-1.0"));
		const FVector2f TopLabelSize = FontMeasure->Measure(TopLabel, Style.ValueTextFont);
		const FVector2f BottomLabelSize =FontMeasure->Measure(BottomLabel, Style.ValueTextFont);

		FSlateDrawElement::MakeText(
			OutDrawElements,
			LayerId,
			AllottedGeometry.ToPaintGeometry(TopLabelSize, FSlateLayoutTransform(FVector2f(LabelInset, ValueLabelTop))),
			TopLabel,
			Style.ValueTextFont,
			ESlateDrawEffect::None,
			Style.ValueTextColor);

		FSlateDrawElement::MakeText(
			OutDrawElements,
			LayerId,
			AllottedGeometry.ToPaintGeometry(BottomLabelSize, FSlateLayoutTransform(FVector2f(LabelInset, WaveBottom - BottomLabelSize.Y))),
			BottomLabel,
			Style.ValueTextFont,
			ESlateDrawEffect::None,
			Style.ValueTextColor);
	}

	void SWaveformLane::DrawWaveform(const FGeometry& WaveGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWaveformLaneData& InData) const
	{
		using namespace WaveformLanePrivate;

		const FVector2f LocalSize = WaveGeometry.GetLocalSize();
		const int32 NumBands = CachedBands.Num();
		const float BandHeight = LocalSize.Y / FMath::Max(1, NumBands);
		const float BandPeakHeight = BandHeight * 0.5f * PeakHeightFraction;
		const float BarPitch = GetBarPitch(Style);
		const FWaveformLaneEnvelope CurrentEnvelope = Envelope.Get(FWaveformLaneEnvelope());
		const FSlateBrush* BarBrush = FAppStyle::Get().GetBrush(TEXT("WhiteBrush"));
		// If a binding supplies the wave, then its bars draw in the binding color, desaturated, since they show the binding's
		// default rather than a value of the card's own. Desaturate lerps the alpha toward zero too, so the opacity is set
		// after it.
		const FLinearColor WaveColor = IsWaveBound.Get(false) ? Style.BoundColor.Desaturate(0.5f) : Style.WaveformColor;
		const FLinearColor BarColor = WaveColor.CopyWithNewOpacity(Style.WaveformOpacity);
		const FLinearColor ClippedBarColor = Style.ClipColor.CopyWithNewOpacity(Style.WaveformOpacity);

		// A wave that plays before its window's start, as a loop's later passes play it, draws desaturated there, which sets
		// the window's start and fade in apart.
		float PlayedBeforeStartSeconds = 0.0f;
		if (CurrentEnvelope.bPlaysBeforeStart)
		{
			float WindowEndSeconds = 0.0f;
			GetWaveformLaneWindowBounds(CurrentEnvelope, InData.DurationSeconds, PlayedBeforeStartSeconds, WindowEndSeconds);
		}
		// Desaturate fades the alpha out along with the color, so the opacity is set apart: well under the bars' own, as a
		// full-strength gray beside the coloured bars is hard on the eyes.
		const FLinearColor BeforeStartBarColor = BarColor.Desaturate(1.0f).CopyWithNewOpacity(BarColor.A * 0.4f);

		for (int32 Band = 0; Band < NumBands; ++Band)
		{
			const TArray<FBarPeaks>& Bars = CachedBands[Band];
			const float BandCenterY = BandHeight * (Band + 0.5f);

			// The top and bottom of the bar at Bar, scaled by Gain, as it draws: at least MinBarHeight, centred on its peaks.
			const auto GetBarSpan = [&](const int32 Bar, const float Gain)
			{
				const float Top = BandCenterY - FMath::Clamp(Bars[Bar].Max * Gain, -1.0f, 1.0f) * BandPeakHeight;
				const float Bottom = BandCenterY - FMath::Clamp(Bars[Bar].Min * Gain, -1.0f, 1.0f) * BandPeakHeight;
				const float Height = FMath::Max(MinBarHeight, Bottom - Top);
				const float SpanTop = (Top + Bottom - Height) * 0.5f;
				return FVector2f(SpanTop, SpanTop + Height);
			};

			const auto DrawSpan = [&](const int32 Bar, const float SpanTop, const float SpanBottom, const FLinearColor& Color)
			{
				if (SpanBottom <= SpanTop)
				{
					return;
				}

				FSlateDrawElement::MakeBox(
					OutDrawElements,
					LayerId,
					WaveGeometry.ToPaintGeometry(FVector2f(Style.BarWidth, SpanBottom - SpanTop), FSlateLayoutTransform(FVector2f(Bar * BarPitch, SpanTop))),
					BarBrush,
					ESlateDrawEffect::None,
					Color);
			};

			for (int32 Bar = 0; Bar < Bars.Num(); ++Bar)
			{
				const float TimeSeconds = InData.DurationSeconds * (static_cast<float>(Bar) / Bars.Num());
				const float Gain = CurrentEnvelope.EvaluateGain(TimeSeconds, InData.DurationSeconds);
				const FVector2f Span = GetBarSpan(Bar, Gain);

				// A loop's later passes play the window at the level, without the first pass's fade in, which a desaturated
				// ghost of the bar at the level shows. The ghost draws only past the bar's own ends, as the bars are
				// translucent, so the bar keeps the colour it has everywhere else rather than blending with the ghost.
				if (CurrentEnvelope.bPlaysBeforeStart && TimeSeconds >= PlayedBeforeStartSeconds && Gain < CurrentEnvelope.LevelLinear)
				{
					// Clipping at the level shows on the ghost, as on the wave before the start.
					const FLinearColor GhostColor = IsWaveformBinClipped(Bars[Bar].Max, Bars[Bar].Min, CurrentEnvelope.LevelLinear) ? ClippedBarColor : BeforeStartBarColor;
					const FVector2f GhostSpan = GetBarSpan(Bar, CurrentEnvelope.LevelLinear);
					DrawSpan(Bar, GhostSpan.X, FMath::Min(Span.X, GhostSpan.Y), GhostColor);
					DrawSpan(Bar, FMath::Max(Span.Y, GhostSpan.X), GhostSpan.Y, GhostColor);
				}

				DrawSpan(Bar, Span.X, Span.Y, IsWaveformBinClipped(Bars[Bar].Max, Bars[Bar].Min, Gain) ? ClippedBarColor : (TimeSeconds < PlayedBeforeStartSeconds ? BeforeStartBarColor : BarColor));
			}
		}
	}

	void SWaveformLane::DrawWindow(const FGeometry& WaveGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float DurationSeconds) const
	{
		float WindowStartSeconds = 0.0f;
		float WindowEndSeconds = 0.0f;
		GetWaveformLaneWindowBounds(Envelope.Get(FWaveformLaneEnvelope()), DurationSeconds, WindowStartSeconds, WindowEndSeconds);

		// The full lane marks the bounds even at the wave's ends, as the mock does, since a bar is grabbed there; the mini
		// lane marks only a window that cuts into the wave.
		if (!bShowEnvelope && WindowStartSeconds <= 0.0f && WindowEndSeconds >= DurationSeconds)
		{
			return;
		}

		const FVector2f LocalSize = WaveGeometry.GetLocalSize();
		const float PixelsPerSecond = DurationSeconds > 0.0f ? LocalSize.X / DurationSeconds : 0.0f;
		const float StartX = WindowStartSeconds * PixelsPerSecond;
		const float EndX = WindowEndSeconds * PixelsPerSecond;
		const FSlateBrush* DimBrush = FAppStyle::Get().GetBrush(TEXT("WhiteBrush"));

		// A wave that plays before the start, as a loop's later passes play it, is desaturated there rather than dimmed.
		if (StartX > 0.0f && !Envelope.Get(FWaveformLaneEnvelope()).bPlaysBeforeStart)
		{
			FSlateDrawElement::MakeBox(
				OutDrawElements,
				LayerId,
				WaveGeometry.ToPaintGeometry(FVector2f(StartX, LocalSize.Y), FSlateLayoutTransform(FVector2f::ZeroVector)),
				DimBrush,
				ESlateDrawEffect::None,
				Style.WindowDimColor);
		}

		if (EndX < LocalSize.X)
		{
			FSlateDrawElement::MakeBox(
				OutDrawElements,
				LayerId,
				WaveGeometry.ToPaintGeometry(FVector2f(LocalSize.X - EndX, LocalSize.Y), FSlateLayoutTransform(FVector2f(EndX, 0.0f))),
				DimBrush,
				ESlateDrawEffect::None,
				Style.WindowDimColor);
		}

		// Inset by half the line, so a bound at either end of the lane is not half clipped away.
		const float HalfThickness = Style.WindowLineThickness * 0.5f;
		const float MaxLineX = FMath::Max(HalfThickness, LocalSize.X - HalfThickness);

		TArray<FVector2f> LinePoints;
		LinePoints.SetNum(2);

		// An end the action never applies grays out. Desaturate fades the alpha out along with the color, so the opacity is
		// set apart.
		const FLinearColor EndLineColor = Envelope.Get(FWaveformLaneEnvelope()).bHasWindowEnd
			? Style.WindowLineColor
			: Style.WindowLineColor.Desaturate(1.0f).CopyWithNewOpacity(Style.WindowLineColor.A * 0.35f);
		// The start last, so a window of no length shows the start the action applies over a grayed end.
		const TPair<float, FLinearColor> Lines[] = { { EndX, EndLineColor }, { StartX, Style.WindowLineColor } };
		for (const TPair<float, FLinearColor>& Line : Lines)
		{
			const float ClampedLineX = FMath::Clamp(Line.Key, HalfThickness, MaxLineX);
			LinePoints[0] = FVector2f(ClampedLineX, 0.0f);
			LinePoints[1] = FVector2f(ClampedLineX, LocalSize.Y);
			FSlateDrawElement::MakeLines(OutDrawElements, LayerId, WaveGeometry.ToPaintGeometry(), LinePoints, ESlateDrawEffect::None, Line.Value, true, Style.WindowLineThickness);
		}
	}

	void SWaveformLane::EndHandleDrag()
	{
		if (DraggedHandle.IsSet())
		{
			DraggedHandle.Reset();
			OnHandleDragEnded.ExecuteIfBound();
		}
	}

	TOptional<FSlateRect> SWaveformLane::GetBindButtonRect(EWaveformLaneHandle Handle, FVector2f WaveSize, float DurationSeconds) const
	{
		using namespace WaveformLanePrivate;

		const TOptional<FVector2f> Center = GetWaveformLaneBoxCenter(Handle, Envelope.Get(FWaveformLaneEnvelope()), DurationSeconds, WaveSize);
		if (!Center.IsSet())
		{
			return { };
		}

		// Beside the box on the side with more room, and only where it fits on the lane, so a press on it reaches the lane
		// and it never covers the box. A lane too narrow for it leaves the binding to the knob bank.
		const bool bOnRight = Center->X <= WaveSize.X * 0.5f;
		const float Left = bOnRight ? Center->X + BoxSize * 0.5f + BoxSpacing : Center->X - BoxSize * 0.5f - BoxSpacing - BindButtonSize;
		if (Left < 0.0f || Left + BindButtonSize > WaveSize.X)
		{
			return { };
		}

		const float Top = FMath::Clamp(Center->Y - BindButtonSize * 0.5f, 0.0f, FMath::Max(0.0f, WaveSize.Y - BindButtonSize));
		return FSlateRect(Left, Top, Left + BindButtonSize, Top + BindButtonSize);
	}

	TOptional<EWaveformLaneHandle> SWaveformLane::FindHoveredBox(FVector2f WavePosition, FVector2f WaveSize) const
	{
		using namespace WaveformLanePrivate;

		const TSharedPtr<const FWaveformLaneData> DataPtr = Data.Get();
		if (!bShowEnvelope || !DataPtr.IsValid() || DataPtr->DurationSeconds <= 0.0f || WaveSize.X < 1.0f)
		{
			return { };
		}

		// Whether the pointer is over BoxHandle's box, its button, or the gap between them, so it can travel from the box
		// onto its button. A lane too narrow for the button leaves the box alone.
		const FWaveformLaneEnvelope CurrentEnvelope = Envelope.Get(FWaveformLaneEnvelope());
		const auto IsOverBoxOrButton = [this, &CurrentEnvelope, &DataPtr, WavePosition, WaveSize](EWaveformLaneHandle BoxHandle)
		{
			const TOptional<FVector2f> Center = GetWaveformLaneBoxCenter(BoxHandle, CurrentEnvelope, DataPtr->DurationSeconds, WaveSize);
			if (!Center.IsSet())
			{
				return false;
			}

			const FSlateRect BoxReach(Center->X - HandleReach, Center->Y - HandleReach, Center->X + HandleReach, Center->Y + HandleReach);
			const TOptional<FSlateRect> ButtonRect = GetBindButtonRect(BoxHandle, WaveSize, DataPtr->DurationSeconds);
			const FSlateRect BoxAndButton = ButtonRect.IsSet()
				? FSlateRect(
					FMath::Min(BoxReach.Left, ButtonRect->Left),
					FMath::Min(BoxReach.Top, ButtonRect->Top),
					FMath::Max(BoxReach.Right, ButtonRect->Right),
					FMath::Max(BoxReach.Bottom, ButtonRect->Bottom))
				: BoxReach;
			return BoxAndButton.ContainsPoint(WavePosition);
		};

		// The hovered box keeps the pointer while it travels onto its button, even over another box a narrow window lays
		// under that button.
		if (HoveredBox.IsSet() && IsOverBoxOrButton(*HoveredBox))
		{
			return HoveredBox;
		}

		// Then a box under the pointer, so a bound box's button, always shown, never takes a press meant for another box.
		const TOptional<EWaveformLaneHandle> Handle = FindWaveformLaneHandleAt(CurrentEnvelope, DataPtr->DurationSeconds, WavePosition, WaveSize, HandleReach);
		if (Handle.IsSet() && IsBoxHandle(*Handle))
		{
			return Handle;
		}

		// Then a bound box's button.
		for (const EWaveformLaneHandle BoxHandle : BoxHandles)
		{
			if (IsBoxBound(BoxHandle) && IsOverBoxOrButton(BoxHandle))
			{
				return BoxHandle;
			}
		}

		return { };
	}

	TOptional<EWaveformLaneHandle> SWaveformLane::FindDraggableHandle(FVector2f WavePosition, FVector2f WaveSize, float& OutDurationSeconds) const
	{
		using namespace WaveformLanePrivate;

		const TSharedPtr<const FWaveformLaneData> DataPtr = Data.Get();
		if (WaveSize.X < 1.0f || !DataPtr.IsValid() || DataPtr->DurationSeconds <= 0.0f || !IsHandleEditable.IsBound())
		{
			return { };
		}

		const float DurationSeconds = DataPtr->DurationSeconds;
		OutDurationSeconds = DurationSeconds;
		const TOptional<EWaveformLaneHandle> Handle = FindWaveformLaneHandleAt(Envelope.Get(FWaveformLaneEnvelope()), DurationSeconds, WavePosition, WaveSize, HandleReach);

		// Only the full lane draws its boxes, so a lane without the envelope drags its bars alone.
		if (!Handle.IsSet() || (!bShowEnvelope && IsBoxHandle(*Handle)))
		{
			return { };
		}

		return IsHandleEditable.Execute(*Handle) ? Handle : TOptional<EWaveformLaneHandle>();
	}

	FGeometry SWaveformLane::MakeWaveGeometry(const FGeometry& Geometry) const
	{
		using namespace WaveformLanePrivate;

		const FVector2f LocalSize = Geometry.GetLocalSize();
		const float WaveTop = bShowAxisLabels ? WaveTopPadding : 0.0f;
		const float WaveBottom = bShowAxisLabels ? LocalSize.Y - TimeRowHeight : LocalSize.Y;
		return Geometry.MakeChild(FVector2f(LocalSize.X, FMath::Max(0.0f, WaveBottom - WaveTop)), FSlateLayoutTransform(FVector2f(0.0f, WaveTop)));
	}

	bool SWaveformLane::IsBoxBound(EWaveformLaneHandle Handle) const
	{
		return IsHandleBound.IsBound() && IsHandleBound.Execute(Handle);
	}

	FCursorReply SWaveformLane::OnCursorQuery(const FGeometry& MyGeometry, const FPointerEvent& CursorEvent) const
	{
		const FGeometry WaveGeometry = MakeWaveGeometry(MyGeometry);
		const FVector2f WavePosition = WaveGeometry.AbsoluteToLocal(CursorEvent.GetScreenSpacePosition());
		const FVector2f WaveSize(WaveGeometry.GetLocalSize());

		if (!DraggedHandle.IsSet() && HoveredBox.IsSet() && CanBindHandle.IsBound() && CanBindHandle.Execute(*HoveredBox) && GetBindBlockedReason(*HoveredBox).IsEmpty())
		{
			const TSharedPtr<const FWaveformLaneData> DataPtr = Data.Get();
			const TOptional<FSlateRect> ButtonRect = DataPtr.IsValid() ? GetBindButtonRect(*HoveredBox, WaveSize, DataPtr->DurationSeconds) : TOptional<FSlateRect>();
			if (ButtonRect.IsSet() && ButtonRect->ContainsPoint(WavePosition))
			{
				return FCursorReply::Cursor(EMouseCursor::Hand);
			}
		}

		float DurationSeconds = 0.0f;
		const TOptional<EWaveformLaneHandle> Handle = DraggedHandle.IsSet() ? DraggedHandle : FindDraggableHandle(WavePosition, WaveSize, DurationSeconds);
		if (Handle.IsSet())
		{
			// A box is grabbed: the hand opens over it and closes for the drag. A window bound's bar slides along the timeline.
			if (WaveformLanePrivate::IsBoxHandle(*Handle))
			{
				return FCursorReply::Cursor(DraggedHandle.IsSet() ? EMouseCursor::GrabHandClosed : EMouseCursor::GrabHand);
			}

			return FCursorReply::Cursor(EMouseCursor::ResizeLeftRight);
		}

		return FCursorReply::Unhandled();
	}

	void SWaveformLane::OnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent)
	{
		EndHandleDrag();
		ClearHoverOffLane();
	}

	FReply SWaveformLane::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
	{
		using namespace WaveformLanePrivate;

		if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
		{
			const FGeometry WaveGeometry = MakeWaveGeometry(MyGeometry);
			const FVector2f WavePosition = WaveGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			const FVector2f WaveSize(WaveGeometry.GetLocalSize());

			// A box's binding button takes the press before the box it sits beside.
			const TSharedPtr<const FWaveformLaneData> DataPtr = Data.Get();
			const TOptional<EWaveformLaneHandle> HoveredOrButton = FindHoveredBox(WavePosition, WaveSize);
			if (HoveredOrButton.IsSet() && DataPtr.IsValid() && CanBindHandle.IsBound() && CanBindHandle.Execute(*HoveredOrButton))
			{
				const TOptional<FSlateRect> ButtonRect = GetBindButtonRect(*HoveredOrButton, WaveSize, DataPtr->DurationSeconds);
				if (ButtonRect.IsSet() && ButtonRect->ContainsPoint(WavePosition))
				{
					// If the button takes no press, then the press ends here, since it is the button's and not the box's.
					if (GetBindBlockedReason(*HoveredOrButton).IsEmpty())
					{
						OnHandleBindRequested.ExecuteIfBound(*HoveredOrButton, FVector2D(WaveGeometry.LocalToAbsolute(FVector2f(ButtonRect->Left, ButtonRect->Bottom))));
					}
					return FReply::Handled();
				}
			}

			float DurationSeconds = 0.0f;
			if (const TOptional<EWaveformLaneHandle> Handle = FindDraggableHandle(WavePosition, WaveSize, DurationSeconds))
			{
				DraggedHandle = Handle;
				DragDurationSeconds = DurationSeconds;
				DragEnvelope = Envelope.Get(FWaveformLaneEnvelope());
				DragLastValue = DragWaveformLaneHandle(*Handle, DragEnvelope, DragDurationSeconds, 0.0f, 0.0f);
				DragStartPosition = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());

				// A dragged box keeps its label, which reads the value the drag writes.
				HoveredBox = IsBoxHandle(*Handle) ? Handle : TOptional<EWaveformLaneHandle>();
				return FReply::Handled().CaptureMouse(SharedThis(this));
			}
		}

		// A left press is handled whether or not a handle drag starts: a drag started on the wave must never fall through
		// to the action row's reorder handler. Other buttons are left to the widgets around the lane, such as a selector
		// row's middle click.
		return MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton ? FReply::Handled() : FReply::Unhandled();
	}

	FReply SWaveformLane::OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
	{
		// Slate delivers a quick second press as a double click alone, and it would bubble to the row underneath, so it
		// is another press here.
		return OnMouseButtonDown(MyGeometry, MouseEvent);
	}

	FReply SWaveformLane::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
	{
		if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton || !HasMouseCapture())
		{
			return FReply::Unhandled();
		}

		EndHandleDrag();

		// The box under the pointer now, as a drag that ends off its box, on the lane or off it, leaves it.
		const FGeometry WaveGeometry = MakeWaveGeometry(MyGeometry);
		const TOptional<EWaveformLaneHandle> NewHoveredBox = IsHovered()
			? FindHoveredBox(WaveGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition()), FVector2f(WaveGeometry.GetLocalSize()))
			: TOptional<EWaveformLaneHandle>();
		if (NewHoveredBox != HoveredBox)
		{
			HoveredBox = NewHoveredBox;
			Invalidate(EInvalidateWidgetReason::Paint);
		}
		return FReply::Handled().ReleaseMouseCapture();
	}

	void SWaveformLane::ClearHoverOffLane()
	{
		// A drag keeps its box hovered when the pointer leaves the lane, so a drag that ends out there clears it.
		if (!IsHovered() && HoveredBox.IsSet())
		{
			HoveredBox.Reset();
			Invalidate(EInvalidateWidgetReason::Paint);
		}
	}

	void SWaveformLane::OnMouseLeave(const FPointerEvent& MouseEvent)
	{
		SLeafWidget::OnMouseLeave(MouseEvent);

		if (!DraggedHandle.IsSet() && HoveredBox.IsSet())
		{
			HoveredBox.Reset();
			Invalidate(EInvalidateWidgetReason::Paint);
		}
		HoveredBindButton.Reset();
	}

	FText SWaveformLane::GetBindBlockedReason(const EWaveformLaneHandle Handle) const
	{
		return GetHandleBindBlockedReason.IsBound() ? GetHandleBindBlockedReason.Execute(Handle) : FText::GetEmpty();
	}

	FText SWaveformLane::GetBindButtonToolTip() const
	{
		return HoveredBindButton.IsSet() ? GetBindBlockedReason(*HoveredBindButton) : FText::GetEmpty();
	}

	FReply SWaveformLane::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
	{
		const FVector2f LocalSize = MyGeometry.GetLocalSize();
		if (!DraggedHandle.IsSet() || !HasMouseCapture() || LocalSize.X < 1.0f)
		{
			const FGeometry WaveGeometry = MakeWaveGeometry(MyGeometry);
			const FVector2f WavePosition = WaveGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
			const FVector2f WaveSize(WaveGeometry.GetLocalSize());
			const TOptional<EWaveformLaneHandle> NewHoveredBox = FindHoveredBox(WavePosition, WaveSize);
			if (NewHoveredBox != HoveredBox)
			{
				HoveredBox = NewHoveredBox;
				Invalidate(EInvalidateWidgetReason::Paint);
			}

			// The box whose binding button is under the cursor, for the tooltip.
			const TSharedPtr<const FWaveformLaneData> DataPtr = Data.Get();
			const TOptional<FSlateRect> ButtonRect = HoveredBox.IsSet() && DataPtr.IsValid() && CanBindHandle.IsBound() && CanBindHandle.Execute(*HoveredBox)
				? GetBindButtonRect(*HoveredBox, WaveSize, DataPtr->DurationSeconds)
				: TOptional<FSlateRect>();
			HoveredBindButton = ButtonRect.IsSet() && ButtonRect->ContainsPoint(WavePosition) ? HoveredBox : TOptional<EWaveformLaneHandle>();
			return FReply::Unhandled();
		}

		// Relative to the press, so pressing alone changes nothing and the handle keeps its offset from the pointer.
		// The vertical travel is measured against the wave's height, the space the outline is drawn in.
		const FVector2f Travel = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition()) - DragStartPosition;
		const float WaveHeight = MakeWaveGeometry(MyGeometry).GetLocalSize().Y;
		const float DeltaYFraction = WaveHeight >= 1.0f ? Travel.Y / WaveHeight : 0.0f;
		const float Value = DragWaveformLaneHandle(*DraggedHandle, DragEnvelope, DragDurationSeconds, Travel.X / LocalSize.X * DragDurationSeconds, DeltaYFraction);
		if (Value != DragLastValue)
		{
			DragLastValue = Value;
			OnHandleDragged.ExecuteIfBound(*DraggedHandle, Value);
			Invalidate(EInvalidateWidgetReason::Paint);
		}

		return FReply::Handled();
	}

	int32 SWaveformLane::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
	{
		using namespace WaveformLanePrivate;

		// MakeBox fills with the tint it is passed; the brush's own tint is not applied for us.
		FSlateDrawElement::MakeBox(OutDrawElements, LayerId, AllottedGeometry.ToPaintGeometry(), &Style.BackgroundBrush, ESlateDrawEffect::None, Style.BackgroundBrush.GetTint(InWidgetStyle));

		const FVector2f LocalSize = AllottedGeometry.GetLocalSize();
		const float WaveBottom = bShowAxisLabels ? LocalSize.Y - TimeRowHeight : LocalSize.Y;
		const FGeometry WaveGeometry = MakeWaveGeometry(AllottedGeometry);
		const FVector2f WaveSize = WaveGeometry.GetLocalSize();

		TArray<FVector2f> CenterLinePoints;
		CenterLinePoints.SetNum(2);
		CenterLinePoints[0] = FVector2f(0.0f, WaveSize.Y * 0.5f);
		CenterLinePoints[1] = FVector2f(WaveSize.X, WaveSize.Y * 0.5f);
		FSlateDrawElement::MakeLines(OutDrawElements, ++LayerId, WaveGeometry.ToPaintGeometry(), CenterLinePoints, ESlateDrawEffect::None, Style.CenterLineColor);

		TSharedPtr<const FWaveformLaneData> DataPtr = Data.Get();
		if (!DataPtr.IsValid() || DataPtr->Channels.Num() == 0 || LocalSize.X < 1.0f)
		{
			return LayerId;
		}

		const float BarPitch = GetBarPitch(Style);
		RebuildBarsIfNeeded(DataPtr.ToSharedRef(), FMath::Max(1, FMath::FloorToInt32((LocalSize.X + Style.BarGap) / BarPitch)));

		DrawWaveform(WaveGeometry, OutDrawElements, ++LayerId, *DataPtr);
		DrawWindow(WaveGeometry, OutDrawElements, ++LayerId, DataPtr->DurationSeconds);

		if (bShowEnvelope)
		{
			DrawEnvelope(WaveGeometry, OutDrawElements, ++LayerId, DataPtr->DurationSeconds);
		}

		if (bShowAxisLabels)
		{
			DrawValueLabels(AllottedGeometry, OutDrawElements, ++LayerId, WaveBottom);
			DrawTimeLabels(AllottedGeometry, OutDrawElements, LayerId, DataPtr->DurationSeconds);
		}

		// Above the axis labels, so a box's label is never hidden under them.
		if (bShowEnvelope)
		{
			LayerId = DrawBoxes(WaveGeometry, OutDrawElements, LayerId + 1, DataPtr->DurationSeconds);
		}

		DrawPlayhead(WaveGeometry, OutDrawElements, ++LayerId, DataPtr->DurationSeconds);

		return LayerId;
	}

	void SWaveformLane::RebuildBarsIfNeeded(const TSharedRef<const FWaveformLaneData>& InDataRef, int32 NumBars) const
	{
		if (CachedData == InDataRef && CachedNumBars == NumBars)
		{
			return;
		}

		const FWaveformLaneData& InData = *InDataRef;

		const int32 NumSourceBins = InData.Channels.Num() > 0 ? InData.Channels[0].Mins.Num() : 0;
		const int32 NumBands = bStackChannels ? FMath::Max(1, InData.Channels.Num()) : 1;

		CachedBands.SetNum(NumBands);

		for (int32 Band = 0; Band < NumBands; ++Band)
		{
			TArray<FBarPeaks>& Bars = CachedBands[Band];
			Bars.SetNumZeroed(NumBars);

			if (NumSourceBins == 0)
			{
				continue;
			}

			for (int32 Bar = 0; Bar < NumBars; ++Bar)
			{
				const int32 FirstBin = (Bar * NumSourceBins) / NumBars;
				const int32 LastBin = FMath::Max(FirstBin + 1, ((Bar + 1) * NumSourceBins) / NumBars);

				float BarMin = 0.0f;
				float BarMax = 0.0f;

				for (int32 Bin = FirstBin; Bin < LastBin && Bin < NumSourceBins; ++Bin)
				{
					if (bStackChannels)
					{
						const FWaveformLanePeaks& ChannelPeaks = InData.Channels[Band];
						BarMin = FMath::Min(BarMin, ChannelPeaks.Mins[Bin]);
						BarMax = FMath::Max(BarMax, ChannelPeaks.Maxs[Bin]);
					}
					else
					{
						for (const FWaveformLanePeaks& ChannelPeaks : InData.Channels)
						{
							BarMax = FMath::Max(BarMax, FMath::Max(FMath::Abs(ChannelPeaks.Mins[Bin]), FMath::Abs(ChannelPeaks.Maxs[Bin])));
						}
						BarMin = -BarMax;
					}
				}

				Bars[Bar] = FBarPeaks{ BarMax, BarMin };
			}
		}

		CachedData = InDataRef;
		CachedNumBars = NumBars;
	}
} // namespace UE::SoundContainer::Editor
