// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Fonts/SlateFontInfo.h"
#include "Input/Reply.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SLeafWidget.h"

class FQueryTraceModel;
struct FSlateBrush;

// The executions of a trace as bars on rows, the first row at the top. A bar spans its execution from its first
// turn to its end: solid while the query runs, faded while it is suspended. Above the rows, a line graph of the
// number of executions the session holds, queued ones included, and of how many of them are ready to run.
//
// A vertical line follows the cursor, with its time from the start of the trace at the bottom. A drag with the
// left button selects a range of time, which is shaded, with its duration at the bottom; a click removes it.
// A double click selects the range of the bar under the cursor and fits it in the view, or fits the whole trace
// if there is no bar. Mouse wheel zooms about the cursor, and a drag with the right or middle button pans.
class SQueryTimeline : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SQueryTimeline) {}
		SLATE_ARGUMENT(TSharedPtr<FQueryTraceModel>, Model)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	virtual FVector2D ComputeDesiredSize(float LayoutScaleMultiplier) const override;
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;

	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual void OnMouseLeave(const FPointerEvent& MouseEvent) override;

private:
	// Shows the time range across the width
	void FitTimeRange(double RangeStart, double RangeEnd, float Width) const;

	void ClampScroll(float Height) const;

	// Index into the model's executions of the bar at the position, or INDEX_NONE
	int32 FindExecutionAt(const FVector2f& LocalPosition) const;

	void PaintRuler(const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const;
	void PaintCountGraph(const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const;
	void PaintCountLine(const struct FQueryCountSeries& Series, int32 MaxCount, const FLinearColor& Color, const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const;
	void PaintRow(int32 Row, const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const;
	void PaintHover(const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const;

	// The selection and the line at the cursor, with their times at the bottom
	void PaintTimeMarkers(const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const;

	// Text on a backing box, centered on X as far as the widget's width allows
	void PaintBottomLabel(const FString& Text, float CenterX, float Bottom, const FLinearColor& Color, const FGeometry& Geometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const;

	float TimeToX(double Time) const { return static_cast<float>((Time - ViewStartTime) * PixelsPerSecond); }
	double XToTime(float X) const { return ViewStartTime + X / PixelsPerSecond; }
	float RowToY(int32 Row) const;

	TSharedPtr<FQueryTraceModel> Model;

	const FSlateBrush* WhiteBrush = nullptr;
	FSlateFontInfo Font;

	// By name index of the model
	TArray<FLinearColor> NameColors;

	// The view shows the whole trace, whatever the width: so until it is zoomed or panned
	bool bFitWholeTrace = true;

	// Set when painted while bFitWholeTrace, as it needs the width
	mutable double ViewStartTime = 0.0;
	mutable double PixelsPerSecond = 1.0;
	mutable float ScrollY = 0.0f;

	bool bPanning = false;

	// The selected range of time. While bSelecting, from where the drag began to the cursor.
	bool bSelecting = false;
	bool bHasSelection = false;
	double SelectionAnchorTime = 0.0;
	double SelectionStartTime = 0.0;
	double SelectionEndTime = 0.0;
	bool bMouseInside = false;
	FVector2f MousePosition = FVector2f::ZeroVector;
	int32 HoveredExecution = INDEX_NONE;
};
