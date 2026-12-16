// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SQueryTimeline.h"

#include "QueryTraceModel.h"

#include "Algo/BinarySearch.h"
#include "Fonts/FontMeasure.h"
#include "Misc/Crc.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/DrawElements.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"

namespace
{
	const float RulerHeight = 22.0f;
	const float RowHeight = 18.0f;
	const float RowPitch = 20.0f;
	const float GraphTop = RulerHeight;
	const float GraphHeight = 64.0f;
	const float RowsTop = GraphTop + GraphHeight + 4.0f;

	// Bars narrower than this have no label
	const float MinLabelWidth = 30.0f;

	const float SuspendedOpacity = 0.3f;

	const FLinearColor BackgroundColor(0.015f, 0.015f, 0.015f, 1.0f);
	const FLinearColor RulerColor(0.04f, 0.04f, 0.04f, 1.0f);
	const FLinearColor GridColor(1.0f, 1.0f, 1.0f, 0.05f);
	const FLinearColor GraphBackgroundColor(0.025f, 0.025f, 0.025f, 1.0f);
	const FLinearColor ExecutionCountColor(0.95f, 0.75f, 0.2f, 1.0f);
	const FLinearColor ReadyCountColor(0.3f, 0.85f, 0.95f, 1.0f);
	const FLinearColor TextColor(0.9f, 0.9f, 0.9f, 1.0f);
	const FLinearColor CursorLineColor(1.0f, 1.0f, 1.0f, 0.45f);
	const FLinearColor SelectionFillColor(0.35f, 0.6f, 1.0f, 0.18f);
	const FLinearColor SelectionEdgeColor(0.5f, 0.75f, 1.0f, 0.9f);
	const FLinearColor LabelBackgroundColor(0.0f, 0.0f, 0.0f, 0.85f);

	FPaintGeometry MakeGeometry(const FGeometry& Geometry, float X, float Y, float Width, float Height)
	{
		return Geometry.ToPaintGeometry(FVector2f(Width, Height), FSlateLayoutTransform(FVector2f(X, Y)));
	}

	FString FormatDuration(double Seconds)
	{
		if (Seconds < 1.0e-3)
		{
			return FString::Printf(TEXT("%.1f us"), Seconds * 1.0e6);
		}
		if (Seconds < 1.0)
		{
			return FString::Printf(TEXT("%.3f ms"), Seconds * 1.0e3);
		}
		return FString::Printf(TEXT("%.3f s"), Seconds);
	}

	// A time on the ruler, in the unit that shows steps of the size as whole numbers
	FString FormatRulerTime(double Seconds, double Step)
	{
		if (Step >= 1.0)
		{
			return FString::Printf(TEXT("%.0f s"), Seconds);
		}
		if (Step >= 1.0e-3)
		{
			return FString::Printf(TEXT("%.0f ms"), Seconds * 1.0e3);
		}
		return FString::Printf(TEXT("%.0f us"), Seconds * 1.0e6);
	}

	// 1, 2 or 5 times a power of ten, the smallest that is not under the value
	double RoundUpToStep(double Value)
	{
		const double Power = FMath::Pow(10.0, FMath::FloorToDouble(FMath::LogX(10.0, Value)));
		const double Fraction = Value / Power;
		return Power * (Fraction <= 1.0 ? 1.0 : Fraction <= 2.0 ? 2.0 : Fraction <= 5.0 ? 5.0 : 10.0);
	}
}

void SQueryTimeline::Construct(const FArguments& InArgs)
{
	Model = InArgs._Model;
	check(Model.IsValid());

	WhiteBrush = FAppStyle::Get().GetBrush("WhiteBrush");
	Font = FCoreStyle::GetDefaultFontStyle("Regular", 8);

	// A hue from the name, so that a query has its color in every trace
	for (const FString& Name : Model->QueryNames)
	{
		NameColors.Add(FLinearColor::MakeFromHSV8(static_cast<uint8>(FCrc::StrCrc32(*Name) & 0xff), 170, 150));
	}

	SetClipping(EWidgetClipping::ClipToBounds);
}

FVector2D SQueryTimeline::ComputeDesiredSize(float LayoutScaleMultiplier) const
{
	return FVector2D(400.0, 200.0);
}

float SQueryTimeline::RowToY(int32 Row) const
{
	return RowsTop + static_cast<float>(Row) * RowPitch - ScrollY;
}

void SQueryTimeline::FitTimeRange(double RangeStart, double RangeEnd, float Width) const
{
	const double Duration = FMath::Max(RangeEnd - RangeStart, 1.0e-6);
	const double Margin = Duration * 0.02;
	PixelsPerSecond = FMath::Max(static_cast<double>(Width), 1.0) / (Duration + 2.0 * Margin);
	ViewStartTime = RangeStart - Margin;
}

void SQueryTimeline::ClampScroll(float Height) const
{
	const float ContentHeight = static_cast<float>(Model->Rows.Num()) * RowPitch;
	ScrollY = FMath::Clamp(ScrollY, 0.0f, FMath::Max(ContentHeight - (Height - RowsTop), 0.0f));
}

int32 SQueryTimeline::FindExecutionAt(const FVector2f& LocalPosition) const
{
	if (LocalPosition.Y < RowsTop)
	{
		return INDEX_NONE;
	}

	const float RowPosition = (LocalPosition.Y - RowsTop + ScrollY) / RowPitch;
	const int32 Row = FMath::FloorToInt32(RowPosition);
	if (!Model->Rows.IsValidIndex(Row) || (RowPosition - static_cast<float>(Row)) * RowPitch > RowHeight)
	{
		return INDEX_NONE;
	}

	// A bar is drawn at least a pixel wide
	const double Time = XToTime(LocalPosition.X);
	const double PixelTime = 1.0 / PixelsPerSecond;

	const TArray<int32>& RowExecutions = Model->Rows[Row];
	const int32 Index = Algo::LowerBoundBy(RowExecutions, Time - PixelTime, [this](int32 ExecutionIndex) { return Model->Executions[ExecutionIndex].EndTime; });
	if (RowExecutions.IsValidIndex(Index) && Model->Executions[RowExecutions[Index]].StartTime <= Time)
	{
		return RowExecutions[Index];
	}
	return INDEX_NONE;
}

int32 SQueryTimeline::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
	const FVector2f Size = AllottedGeometry.GetLocalSize();
	if (bFitWholeTrace)
	{
		FitTimeRange(Model->StartTime, Model->EndTime, Size.X);
	}
	ClampScroll(Size.Y);

	FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(AllottedGeometry, 0.0f, 0.0f, Size.X, Size.Y), WhiteBrush, ESlateDrawEffect::None, BackgroundColor);

	// Rows take three layers: suspended bars, running spans, labels
	const int32 RowsLayerId = LayerId + 1;
	const int32 FirstRow = FMath::Max(FMath::FloorToInt32(ScrollY / RowPitch), 0);
	const int32 LastRow = FMath::Min(FMath::FloorToInt32((ScrollY + Size.Y - RowsTop) / RowPitch), Model->Rows.Num() - 1);
	for (int32 Row = FirstRow; Row <= LastRow; ++Row)
	{
		PaintRow(Row, AllottedGeometry, OutDrawElements, RowsLayerId);
	}

	const int32 RulerLayerId = RowsLayerId + 3;
	PaintRuler(AllottedGeometry, OutDrawElements, RulerLayerId);
	PaintCountGraph(AllottedGeometry, OutDrawElements, RulerLayerId);

	const int32 MarkersLayerId = RulerLayerId + 2;
	PaintTimeMarkers(AllottedGeometry, OutDrawElements, MarkersLayerId);

	const int32 HoverLayerId = MarkersLayerId + 3;
	if (bMouseInside && !bPanning && !bSelecting && HoveredExecution != INDEX_NONE)
	{
		PaintHover(AllottedGeometry, OutDrawElements, HoverLayerId);
	}

	return HoverLayerId + 2;
}

void SQueryTimeline::PaintRuler(const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const
{
	const FVector2f Size = Geometry.GetLocalSize();

	FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(Geometry, 0.0f, 0.0f, Size.X, RulerHeight), WhiteBrush, ESlateDrawEffect::None, RulerColor);

	// Times on the ruler are from the first event of the trace
	const double Step = RoundUpToStep(100.0 / PixelsPerSecond);
	const double Origin = Model->StartTime;
	const double ViewEndTime = XToTime(Size.X);
	for (double Tick = FMath::FloorToDouble((ViewStartTime - Origin) / Step) * Step; Tick + Origin <= ViewEndTime; Tick += Step)
	{
		const float X = FMath::RoundToFloat(TimeToX(Tick + Origin));
		FSlateDrawElement::MakeBox(OutDrawElements, LayerId + 1, MakeGeometry(Geometry, X, 0.0f, 1.0f, Size.Y), WhiteBrush, ESlateDrawEffect::None, GridColor);
		FSlateDrawElement::MakeText(OutDrawElements, LayerId + 1, MakeGeometry(Geometry, X + 4.0f, 4.0f, 100.0f, RulerHeight), FormatRulerTime(Tick, Step), Font, ESlateDrawEffect::None, TextColor);
	}
}

void SQueryTimeline::PaintCountGraph(const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const
{
	const float Width = Geometry.GetLocalSize().X;

	FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(Geometry, 0.0f, GraphTop, Width, GraphHeight), WhiteBrush, ESlateDrawEffect::None, GraphBackgroundColor);
	FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(Geometry, 0.0f, GraphTop + GraphHeight, Width, 1.0f), WhiteBrush, ESlateDrawEffect::None, GridColor);

	// Both lines on the scale of the larger count: a ready execution is one the session holds
	const int32 MaxCount = FMath::Max(Model->ExecutionCounts.MaxCount, Model->ReadyCounts.MaxCount);
	PaintCountLine(Model->ExecutionCounts, MaxCount, ExecutionCountColor, Geometry, OutDrawElements, LayerId + 1);
	PaintCountLine(Model->ReadyCounts, MaxCount, ReadyCountColor, Geometry, OutDrawElements, LayerId + 1);

	const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
	float LabelX = 4.0f;
	const auto PaintLabel = [&](const TCHAR* Name, const FQueryCountSeries& Series, const FLinearColor& Color)
	{
		FString Label = FString::Printf(TEXT("%s: max %d"), Name, Series.MaxCount);
		if (bMouseInside)
		{
			Label += FString::Printf(TEXT(", %d at cursor"), Series.GetCountAt(XToTime(MousePosition.X)));
		}
		FSlateDrawElement::MakeText(OutDrawElements, LayerId + 1, MakeGeometry(Geometry, LabelX, GraphTop + 2.0f, Width, 14.0f), Label, Font, ESlateDrawEffect::None, Color);
		LabelX += FontMeasure->Measure(Label, Font).X + 24.0f;
	};
	PaintLabel(TEXT("Queued + executing"), Model->ExecutionCounts, ExecutionCountColor);
	PaintLabel(TEXT("Ready to execute"), Model->ReadyCounts, ReadyCountColor);
}

void SQueryTimeline::PaintCountLine(const FQueryCountSeries& Series, int32 MaxCount, const FLinearColor& Color, const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const
{
	const float Width = Geometry.GetLocalSize().X;
	const TArray<FQueryCountSample>& Samples = Series.Samples;

	const float PlotTop = GraphTop + 16.0f;
	const float PlotBottom = GraphTop + GraphHeight - 3.0f;
	const float CountScale = (PlotBottom - PlotTop) / static_cast<float>(FMath::Max(MaxCount, 1));
	const auto CountToY = [PlotBottom, CountScale](int32 Count) { return PlotBottom - static_cast<float>(Count) * CountScale; };

	// The sample in force at the left edge, then every one in view
	const double ViewEndTime = XToTime(Width);
	int32 Index = Algo::UpperBoundBy(Samples, ViewStartTime, &FQueryCountSample::Time);
	int32 Count = Index > 0 ? Samples[Index - 1].Count : 0;

	// A step line. The samples of one pixel column make one vertical stroke, from the least to the most.
	TArray<FVector2f> Points;
	Points.Add(FVector2f(0.0f, CountToY(Count)));
	while (Index < Samples.Num() && Samples[Index].Time <= ViewEndTime)
	{
		const float X = FMath::RoundToFloat(TimeToX(Samples[Index].Time));
		int32 ColumnMin = Count;
		int32 ColumnMax = Count;
		for (; Index < Samples.Num() && FMath::RoundToFloat(TimeToX(Samples[Index].Time)) == X; ++Index)
		{
			Count = Samples[Index].Count;
			ColumnMin = FMath::Min(ColumnMin, Count);
			ColumnMax = FMath::Max(ColumnMax, Count);
		}

		Points.Add(FVector2f(X, Points.Last().Y));
		Points.Add(FVector2f(X, CountToY(ColumnMin)));
		Points.Add(FVector2f(X, CountToY(ColumnMax)));
		Points.Add(FVector2f(X, CountToY(Count)));
	}
	Points.Add(FVector2f(FMath::Min(Width, TimeToX(Model->EndTime)), Points.Last().Y));

	FSlateDrawElement::MakeLines(OutDrawElements, LayerId, Geometry.ToPaintGeometry(), MoveTemp(Points), ESlateDrawEffect::None, Color, /*bAntialias =*/false, 1.0f);
}

void SQueryTimeline::PaintRow(int32 Row, const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const
{
	const float Width = Geometry.GetLocalSize().X;
	const float Y = RowToY(Row);
	const double ViewEndTime = XToTime(Width);

	const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();

	const TArray<int32>& RowExecutions = Model->Rows[Row];
	int32 Index = Algo::LowerBoundBy(RowExecutions, ViewStartTime, [this](int32 ExecutionIndex) { return Model->Executions[ExecutionIndex].EndTime; });

	// Right edge of what is drawn on the row. A bar under a pixel wide that begins left of it is not drawn.
	float DrawnRight = -1.0f;

	for (; Index < RowExecutions.Num(); ++Index)
	{
		const int32 ExecutionIndex = RowExecutions[Index];
		const FQueryExecution& Execution = Model->Executions[ExecutionIndex];
		if (Execution.StartTime > ViewEndTime)
		{
			break;
		}

		const float Left = FMath::Max(TimeToX(Execution.StartTime), 0.0f);
		const float Right = FMath::Max(FMath::Min(TimeToX(Execution.EndTime), Width), Left + 1.0f);
		if (Right - Left <= 1.0f && Left < DrawnRight)
		{
			continue;
		}
		DrawnRight = Right;

		FLinearColor Color = NameColors[Execution.NameIndex];
		if (ExecutionIndex == HoveredExecution)
		{
			Color = FMath::Lerp(Color, FLinearColor::White, 0.35f);
		}

		FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(Geometry, Left, Y, Right - Left, RowHeight), WhiteBrush, ESlateDrawEffect::None, Color.CopyWithNewOpacity(SuspendedOpacity));

		float SpanDrawnRight = -1.0f;
		int32 SpanIndex = Algo::LowerBoundBy(Execution.ActiveSpans, ViewStartTime, &FQueryActiveSpan::EndTime);
		for (; SpanIndex < Execution.ActiveSpans.Num(); ++SpanIndex)
		{
			const FQueryActiveSpan& Span = Execution.ActiveSpans[SpanIndex];
			if (Span.StartTime > ViewEndTime)
			{
				break;
			}

			const float SpanLeft = FMath::Max(TimeToX(Span.StartTime), Left);
			const float SpanRight = FMath::Min(FMath::Max(TimeToX(Span.EndTime), SpanLeft + 1.0f), Right);
			if (SpanRight - SpanLeft <= 1.0f && SpanLeft < SpanDrawnRight)
			{
				continue;
			}
			SpanDrawnRight = SpanRight;

			FSlateDrawElement::MakeBox(OutDrawElements, LayerId + 1, MakeGeometry(Geometry, SpanLeft, Y, SpanRight - SpanLeft, RowHeight), WhiteBrush, ESlateDrawEffect::None, Color);
		}

		if (Right - Left >= MinLabelWidth)
		{
			const FString& Name = Model->QueryNames[Execution.NameIndex];
			const int32 LastCharacter = FontMeasure->FindLastWholeCharacterIndexBeforeOffset(Name, Font, FMath::FloorToInt32(Right - Left - 6.0f));
			if (LastCharacter >= 0)
			{
				FSlateDrawElement::MakeText(OutDrawElements, LayerId + 2, MakeGeometry(Geometry, Left + 3.0f, Y + 2.0f, Right - Left, RowHeight), Name, 0, LastCharacter + 1, Font, ESlateDrawEffect::None, FLinearColor::White);
			}
		}
	}
}

void SQueryTimeline::PaintTimeMarkers(const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const
{
	const FVector2f Size = Geometry.GetLocalSize();
	const float Top = RulerHeight;

	if (bHasSelection)
	{
		const float Left = FMath::Clamp(TimeToX(SelectionStartTime), -1.0f, Size.X + 1.0f);
		const float Right = FMath::Clamp(TimeToX(SelectionEndTime), -1.0f, Size.X + 1.0f);
		FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(Geometry, Left, Top, Right - Left, Size.Y - Top), WhiteBrush, ESlateDrawEffect::None, SelectionFillColor);
		FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(Geometry, Left, Top, 1.0f, Size.Y - Top), WhiteBrush, ESlateDrawEffect::None, SelectionEdgeColor);
		FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(Geometry, Right, Top, 1.0f, Size.Y - Top), WhiteBrush, ESlateDrawEffect::None, SelectionEdgeColor);

		// Above the cursor's time, so that both can be read while the selection is dragged
		const float VisibleLeft = FMath::Max(Left, 0.0f);
		const float VisibleRight = FMath::Min(Right, Size.X);
		if (VisibleRight >= VisibleLeft)
		{
			PaintBottomLabel(FormatDuration(SelectionEndTime - SelectionStartTime), (VisibleLeft + VisibleRight) * 0.5f, Size.Y - 22.0f, SelectionEdgeColor, Geometry, OutDrawElements, LayerId + 1);
		}
	}

	if (bMouseInside && !bPanning)
	{
		const float X = FMath::RoundToFloat(MousePosition.X);
		FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(Geometry, X, Top, 1.0f, Size.Y - Top), WhiteBrush, ESlateDrawEffect::None, CursorLineColor);
		PaintBottomLabel(FormatDuration(FMath::Max(XToTime(MousePosition.X) - Model->StartTime, 0.0)), X, Size.Y - 2.0f, TextColor, Geometry, OutDrawElements, LayerId + 1);
	}
}

void SQueryTimeline::PaintBottomLabel(const FString& Text, float CenterX, float Bottom, const FLinearColor& Color, const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const
{
	const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
	const float Padding = 4.0f;
	const float Width = FontMeasure->Measure(Text, Font).X + 2.0f * Padding;
	const float Height = 18.0f;
	const float X = FMath::Clamp(CenterX - Width * 0.5f, 0.0f, FMath::Max(Geometry.GetLocalSize().X - Width, 0.0f));
	const float Y = Bottom - Height;

	FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(Geometry, X, Y, Width, Height), WhiteBrush, ESlateDrawEffect::None, LabelBackgroundColor);
	FSlateDrawElement::MakeText(OutDrawElements, LayerId + 1, MakeGeometry(Geometry, X + Padding, Y + 2.0f, Width, Height), Text, Font, ESlateDrawEffect::None, Color);
}

void SQueryTimeline::PaintHover(const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const
{
	const FQueryExecution& Execution = Model->Executions[HoveredExecution];
	const double Duration = Execution.EndTime - Execution.StartTime;
	const double ActiveTime = Execution.GetActiveTime();

	const FString Lines[] =
	{
		Model->QueryNames[Execution.NameIndex],
		FString::Printf(TEXT("Start %s, duration %s, queued %s before"), *FormatDuration(Execution.StartTime - Model->StartTime), *FormatDuration(Duration), *FormatDuration(Execution.StartTime - Execution.QueuedTime)),
		FString::Printf(TEXT("Running %s in %d turns, suspended %s"), *FormatDuration(ActiveTime), Execution.ActiveSpans.Num(), *FormatDuration(Duration - ActiveTime)),
		FString::Printf(TEXT("Row %d"), Execution.Row),
	};

	const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
	const float LineHeight = 14.0f;
	const float Padding = 6.0f;

	float TextWidth = 0.0f;
	for (const FString& Line : Lines)
	{
		TextWidth = FMath::Max(TextWidth, FontMeasure->Measure(Line, Font).X);
	}

	const FVector2f Size = Geometry.GetLocalSize();
	const float BoxWidth = TextWidth + 2.0f * Padding;
	const float BoxHeight = LineHeight * static_cast<float>(UE_ARRAY_COUNT(Lines)) + 2.0f * Padding;
	const float X = FMath::Clamp(MousePosition.X + 14.0f, 0.0f, FMath::Max(Size.X - BoxWidth, 0.0f));
	const float Y = FMath::Clamp(MousePosition.Y + 18.0f, 0.0f, FMath::Max(Size.Y - BoxHeight, 0.0f));

	FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(Geometry, X - 1.0f, Y - 1.0f, BoxWidth + 2.0f, BoxHeight + 2.0f), WhiteBrush, ESlateDrawEffect::None, NameColors[Execution.NameIndex]);
	FSlateDrawElement::MakeBox(OutDrawElements, LayerId, MakeGeometry(Geometry, X, Y, BoxWidth, BoxHeight), WhiteBrush, ESlateDrawEffect::None, FLinearColor(0.02f, 0.02f, 0.02f, 1.0f));
	for (int32 LineIndex = 0; LineIndex < UE_ARRAY_COUNT(Lines); ++LineIndex)
	{
		FSlateDrawElement::MakeText(OutDrawElements, LayerId + 1, MakeGeometry(Geometry, X + Padding, Y + Padding + LineHeight * static_cast<float>(LineIndex), TextWidth, LineHeight), Lines[LineIndex], Font, ESlateDrawEffect::None, TextColor);
	}
}

FReply SQueryTimeline::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	MousePosition = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());

	if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
	{
		// A click that does not move leaves no selection
		bSelecting = true;
		bHasSelection = false;
		SelectionAnchorTime = XToTime(MousePosition.X);
		return FReply::Handled().CaptureMouse(SharedThis(this));
	}

	if (!bSelecting)
	{
		bPanning = true;
		return FReply::Handled().CaptureMouse(SharedThis(this));
	}
	return FReply::Handled();
}

FReply SQueryTimeline::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	const bool bLeftButton = MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton;
	if ((bSelecting && bLeftButton) || (bPanning && !bLeftButton))
	{
		bSelecting = false;
		bPanning = false;
		HoveredExecution = FindExecutionAt(MousePosition);
		return FReply::Handled().ReleaseMouseCapture();
	}
	return FReply::Unhandled();
}

FReply SQueryTimeline::OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
	{
		return FReply::Unhandled();
	}

	const float Width = MyGeometry.GetLocalSize().X;
	const int32 ExecutionIndex = FindExecutionAt(MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition()));
	if (ExecutionIndex != INDEX_NONE)
	{
		const FQueryExecution& Execution = Model->Executions[ExecutionIndex];
		bHasSelection = true;
		SelectionStartTime = Execution.StartTime;
		SelectionEndTime = Execution.EndTime;
		FitTimeRange(Execution.StartTime, Execution.EndTime, Width);
	}
	bFitWholeTrace = ExecutionIndex == INDEX_NONE;
	return FReply::Handled();
}

FReply SQueryTimeline::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	bMouseInside = true;
	MousePosition = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());

	if (bSelecting && HasMouseCapture())
	{
		const double Time = XToTime(MousePosition.X);
		SelectionStartTime = FMath::Min(SelectionAnchorTime, Time);
		SelectionEndTime = FMath::Max(SelectionAnchorTime, Time);
		bHasSelection = bHasSelection || FMath::Abs(TimeToX(Time) - TimeToX(SelectionAnchorTime)) >= 2.0f;
	}
	else if (bPanning && HasMouseCapture())
	{
		const FVector2f Delta = FVector2f(MouseEvent.GetCursorDelta()) / MyGeometry.Scale;
		ViewStartTime -= Delta.X / PixelsPerSecond;
		bFitWholeTrace = bFitWholeTrace && Delta.X == 0.0f;
		ScrollY -= Delta.Y;
		ClampScroll(MyGeometry.GetLocalSize().Y);
	}
	else
	{
		HoveredExecution = FindExecutionAt(MousePosition);
	}
	return FReply::Handled();
}

FReply SQueryTimeline::OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	const FVector2f LocalPosition = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());

	if (MouseEvent.IsShiftDown())
	{
		ScrollY -= MouseEvent.GetWheelDelta() * RowPitch * 3.0f;
		ClampScroll(MyGeometry.GetLocalSize().Y);
	}
	else
	{
		const double TimeAtCursor = XToTime(LocalPosition.X);
		PixelsPerSecond = FMath::Clamp(PixelsPerSecond * FMath::Pow(1.25, static_cast<double>(MouseEvent.GetWheelDelta())), 1.0e-3, 1.0e10);
		ViewStartTime = TimeAtCursor - LocalPosition.X / PixelsPerSecond;
		bFitWholeTrace = false;
	}

	HoveredExecution = FindExecutionAt(LocalPosition);
	return FReply::Handled();
}

void SQueryTimeline::OnMouseLeave(const FPointerEvent& MouseEvent)
{
	bMouseInside = false;
	HoveredExecution = INDEX_NONE;
}
