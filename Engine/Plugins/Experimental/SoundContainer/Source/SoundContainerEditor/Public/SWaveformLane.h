// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Brushes/SlateRoundedBoxBrush.h"
#include "Delegates/Delegate.h"
#include "Fonts/SlateFontInfo.h"
#include "Internationalization/Text.h"
#include "Math/Color.h"
#include "Misc/Attribute.h"
#include "Misc/Optional.h"
#include "Styling/ISlateStyle.h" // SLATE_STYLE_ARGUMENT's overloads need the complete type
#include "Styling/SlateWidgetStyle.h"
#include "Styling/SlateWidgetStyleAsset.h" // as does this one, for its USlateWidgetStyleAsset overloads
#include "Templates/SharedPointer.h"
#include "WaveformLaneData.h"
#include "Widgets/SLeafWidget.h"

#define UE_API SOUNDCONTAINEREDITOR_API

namespace UE::SoundContainer::Editor
{
	// Visual constants for SWaveformLane; registered as "SoundContainerEditor.WaveformLane" in FSlateStyle.
	struct UE_INTERNAL FWaveformLaneStyle : public FSlateWidgetStyle
	{
		UE_API FWaveformLaneStyle();

		UE_API static const FWaveformLaneStyle& GetDefault();
		UE_API virtual void GetResources(TArray<const FSlateBrush*>& OutBrushes) const override;
		virtual const FName GetTypeName() const override { return TypeName; }

		UE_API static const FName TypeName;

		FSlateRoundedBoxBrush BackgroundBrush;
		float BarGap;
		float BarWidth;

		// The binding button beside a box while the box is hovered, which the knobs of a host's card show too: its shape,
		// filled with BindButtonColor and its chain icon (see GetBindButtonIcon) tinted BindIconColor, or BoundColor and
		// BoundIconColor while the value is bound.
		FSlateRoundedBoxBrush BindButtonBrush;
		FLinearColor BindButtonColor;
		FLinearColor BindIconColor;
		FLinearColor BoundColor;
		FLinearColor BoundIconColor;

		FLinearColor CenterLineColor;
		FLinearColor ClipColor;
		FLinearColor EnvelopeColor;

		// A box handle's shape and rim; MakeBox fills it with HandleColor.
		FSlateRoundedBoxBrush HandleBrush;
		FLinearColor HandleColor;

		// The label beside a hovered or bound box.
		FSlateRoundedBoxBrush HandleLabelBrush;
		FLinearColor HandleLabelColor;
		FSlateFontInfo HandleLabelFont;

		FLinearColor PlayheadColor;
		FLinearColor TimeTextColor;
		FSlateFontInfo TimeTextFont;
		FLinearColor ValueTextColor;
		FSlateFontInfo ValueTextFont;
		FLinearColor WaveformColor;
		float WaveformOpacity;
		FLinearColor WindowDimColor;
		FLinearColor WindowLineColor;
		float WindowLineThickness;
	};

	// The chain icon on every binding button the container's editors show, a lane box's, a knob's and a lane's wave's, and on
	// those of an editor that hosts them. If bIsBound is true, then the icon is the linked chain ("Icons.Link"), else the
	// broken chain ("Icons.Unlink").
	UE_INTERNAL UE_API const FSlateBrush* GetBindButtonIcon(bool bIsBound);

	DECLARE_DELEGATE_RetVal_OneParam(bool, FIsWaveformLaneHandleEditable, EWaveformLaneHandle /* Handle */);
	DECLARE_DELEGATE_RetVal_OneParam(bool, FIsWaveformLaneHandleBindable, EWaveformLaneHandle /* Handle */);
	DECLARE_DELEGATE_RetVal_OneParam(bool, FIsWaveformLaneHandleBound, EWaveformLaneHandle /* Handle */);
	DECLARE_DELEGATE_RetVal_OneParam(FText, FGetWaveformLaneHandleLabel, EWaveformLaneHandle /* Handle */);
	DECLARE_DELEGATE_TwoParams(FOnWaveformLaneHandleDragged, EWaveformLaneHandle /* Handle */, float /* Value */);
	DECLARE_DELEGATE_TwoParams(FOnWaveformLaneHandleBindRequested, EWaveformLaneHandle /* Handle */, const FVector2D& /* ScreenPosition */);

	// Paints fixed-resolution min/max peak bins for one sound as a compact lane of bars. Owns no
	// audio data: Data is supplied by the caller (typically from FSoundWaveLaneDataCache) and is
	// never (re)built from OnPaint. A null Data attribute paints background and center line only.
	// The full lane (bShowEnvelope) draws a box for the fade in, the level and the fade out on the envelope (see
	// GetWaveformLaneBoxCenter). A drag that starts on an editable box or a window bound's bar (see
	// FindWaveformLaneHandleAt) reports the handle's new values; the owner writes them, and the lane follows through
	// Envelope. Hovering a box shows its label and a binding button, which asks the owner for the box's binding menu;
	// a bound box keeps both in view. The pointer is a grab hand over an editable box, closed while it drags, and a
	// resize arrow over a bar.
	class UE_INTERNAL SWaveformLane : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SWaveformLane)
			: _bShowAxisLabels(false)
			, _bShowEnvelope(false)
			, _bStackChannels(false)
			, _LaneHeight(76.0f)
			, _Style(nullptr)
			{ }

			SLATE_ARGUMENT(bool, bShowAxisLabels) // +-1.0 on the wave and a start/middle/end time row under it
			SLATE_ARGUMENT(bool, bShowEnvelope) // the envelope's outline and boxes over the bars, and the window's bounds wherever they fall, as the mock draws them
			SLATE_ARGUMENT(bool, bStackChannels) // false: one lane of per-bin max magnitude across channels
			SLATE_ATTRIBUTE(TSharedPtr<const FWaveformLaneData>, Data)
			SLATE_ATTRIBUTE(FWaveformLaneEnvelope, Envelope)
			SLATE_ATTRIBUTE(bool, IsWaveBound) // a binding supplies the wave: its bars and envelope draw in a desaturated BoundColor
			SLATE_ARGUMENT(float, LaneHeight) // desired height, 76 by default (16 for a collapsed summary); a taller slot stretches the lane
			SLATE_ATTRIBUTE(TOptional<float>, PlayheadSeconds)
			SLATE_STYLE_ARGUMENT(FWaveformLaneStyle, Style) // unset: "SoundContainerEditor.WaveformLane" from the SoundContainerStyle set
			SLATE_EVENT(FIsWaveformLaneHandleBindable, CanBindHandle) // unbound, no box shows a binding button
			SLATE_EVENT(FGetWaveformLaneHandleLabel, GetHandleBindBlockedReason) // why a box's binding button takes no press, as when no parameter can drive its value, shown as its tooltip; empty, or unbound, while it can bind
			SLATE_EVENT(FGetWaveformLaneHandleLabel, GetHandleLabel) // a hovered or bound box's label; unbound, none shows
			SLATE_EVENT(FIsWaveformLaneHandleBound, IsHandleBound) // unbound, no box reads as bound
			SLATE_EVENT(FIsWaveformLaneHandleEditable, IsHandleEditable) // unbound, nothing on the lane drags
			SLATE_EVENT(FOnWaveformLaneHandleBindRequested, OnHandleBindRequested) // a press on a box's binding button, with the screen position under the button
			SLATE_EVENT(FSimpleDelegate, OnHandleDragEnded) // on release, when the drag loses its capture, or when the lane is destroyed mid-drag
			SLATE_EVENT(FOnWaveformLaneHandleDragged, OnHandleDragged) // each value a drag reaches (see DragWaveformLaneHandle)
		SLATE_END_ARGS()

		UE_API virtual ~SWaveformLane() override;

		UE_API void Construct(const FArguments& InArgs);

		UE_API virtual FVector2D ComputeDesiredSize(float) const override;

	private:
		// One drawable band's peaks for one bar, before gain and clamping are applied at paint time.
		struct FBarPeaks
		{
			float Max = 0.0f;
			float Min = 0.0f;
		};

		// WaveGeometry is the area the bars span, above the time row when axis labels show.
		// Draws from LayerId up, and returns the last layer it used.
		int32 DrawBoxes(const FGeometry& WaveGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float DurationSeconds) const;
		void DrawEnvelope(const FGeometry& WaveGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float DurationSeconds) const;
		void DrawPlayhead(const FGeometry& WaveGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float DurationSeconds) const;
		void DrawTimeLabels(const FGeometry& AllottedGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float DurationSeconds) const;
		void DrawValueLabels(const FGeometry& AllottedGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float WaveBottom) const;
		void DrawWaveform(const FGeometry& WaveGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWaveformLaneData& InData) const;
		void DrawWindow(const FGeometry& WaveGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId, float DurationSeconds) const;
		void EndHandleDrag();

		// Clears the hovered box once the pointer is off the lane. Not for the destructor, as it invalidates the lane.
		void ClearHoverOffLane();

		// The rectangle, within the wave area of WaveSize, of the binding button beside the box of Handle: on the box's
		// right in the wave's left half, and on its left in the right half, so the label beside it stays on the lane.
		// Unset while the box has no center (see GetWaveformLaneBoxCenter).
		TOptional<FSlateRect> GetBindButtonRect(EWaveformLaneHandle Handle, FVector2f WaveSize, float DurationSeconds) const;

		// The box handle the pointer at WavePosition, within the wave area of WaveSize, is over: the hovered box while the
		// pointer is over it, its binding button or the gap between them; else the box under the pointer; else a bound box's
		// button. Unset on a lane without the envelope, without a wave, or off every box.
		TOptional<EWaveformLaneHandle> FindHoveredBox(FVector2f WavePosition, FVector2f WaveSize) const;

		// Why Handle's binding button takes no press (see GetHandleBindBlockedReason); empty while it can bind.
		FText GetBindBlockedReason(EWaveformLaneHandle Handle) const;

		// The lane's tooltip: why the binding button under the cursor takes no press, and empty everywhere else.
		FText GetBindButtonToolTip() const;

		// The handle a press at WavePosition, within the wave area of WaveSize, would drag, if it is editable and there is
		// a wave. OutDurationSeconds is the duration of the data it was found against.
		TOptional<EWaveformLaneHandle> FindDraggableHandle(FVector2f WavePosition, FVector2f WaveSize, float& OutDurationSeconds) const;

		// The area the bars span within Geometry, as OnPaint lays it out: below the top padding and above the time row
		// when axis labels show.
		FGeometry MakeWaveGeometry(const FGeometry& Geometry) const;

		bool IsBoxBound(EWaveformLaneHandle Handle) const;

		UE_API virtual FCursorReply OnCursorQuery(const FGeometry& MyGeometry, const FPointerEvent& CursorEvent) const override;
		UE_API virtual void OnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent) override;
		UE_API virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
		UE_API virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
		UE_API virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
		UE_API virtual void OnMouseLeave(const FPointerEvent& MouseEvent) override;
		UE_API virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
		UE_API virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;

		// Regroups InData's fixed-resolution bins to one entry per bar (and, when bStackChannels, per
		// channel band); a no-op when neither the data nor the bar count changed since the last call.
		void RebuildBarsIfNeeded(const TSharedRef<const FWaveformLaneData>& InDataRef, int32 NumBars) const;

		bool bShowAxisLabels = false;
		bool bShowEnvelope = false;
		bool bStackChannels = false;
		FIsWaveformLaneHandleBindable CanBindHandle;
		FGetWaveformLaneHandleLabel GetHandleBindBlockedReason;
		TAttribute<TSharedPtr<const FWaveformLaneData>> Data;
		TAttribute<FWaveformLaneEnvelope> Envelope;
		TAttribute<bool> IsWaveBound;
		FGetWaveformLaneHandleLabel GetHandleLabel;
		FIsWaveformLaneHandleBound IsHandleBound;
		FIsWaveformLaneHandleEditable IsHandleEditable;
		float LaneHeight = 76.0f;
		FOnWaveformLaneHandleBindRequested OnHandleBindRequested;
		FSimpleDelegate OnHandleDragEnded;
		FOnWaveformLaneHandleDragged OnHandleDragged;
		TAttribute<TOptional<float>> PlayheadSeconds;
		FWaveformLaneStyle Style;

		// Set from a press that starts a handle drag to its release, which measures from the envelope as it stood
		// at the press, and from where the press landed in local units.
		TOptional<EWaveformLaneHandle> DraggedHandle;
		float DragDurationSeconds = 0.0f;
		FWaveformLaneEnvelope DragEnvelope;
		float DragLastValue = 0.0f;
		FVector2f DragStartPosition = FVector2f::ZeroVector;

		// The box under the pointer, or whose binding button is, between moves; unset off the boxes and while dragging.
		TOptional<EWaveformLaneHandle> HoveredBox;

		// The box whose binding button is under the cursor, which the tooltip speaks for.
		TOptional<EWaveformLaneHandle> HoveredBindButton;

		// Outer index is the band (1 unless bStackChannels); inner index is the bar.
		mutable TArray<TArray<FBarPeaks>> CachedBands;
		// Shared, not a raw pointer: freed data could otherwise be replaced at the same address and look unchanged.
		mutable TSharedPtr<const FWaveformLaneData> CachedData;
		mutable int32 CachedNumBars = 0;
	};
} // namespace UE::SoundContainer::Editor

#undef UE_API
