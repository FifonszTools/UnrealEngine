// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "Math/Vector2D.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

struct FSlateColor;

/**
 * Grip in the top left corner of a camera preview. Previews are anchored to the bottom right of their viewport, so
 * dragging up grows them. The owner converts the drag to a size (see CameraPreview::GetPreviewSizeForHeight).
 */
class SCameraPreviewResizeGrip : public SCompoundWidget
{
public:

	DECLARE_DELEGATE_OneParam(FOnResized, const FVector2f& /*DragDelta*/);

	SLATE_BEGIN_ARGS(SCameraPreviewResizeGrip) {}

		/** Called when a drag starts */
		SLATE_EVENT(FSimpleDelegate, OnResizeStarted)

		/** Called while dragging, with the offset from the drag start in slate units */
		SLATE_EVENT(FOnResized, OnResized)

		/** Called when the drag ends or the mouse capture is lost */
		SLATE_EVENT(FSimpleDelegate, OnResizeEnded)

	SLATE_END_ARGS()

	UNREALED_API void Construct(const FArguments& InArgs);

	/** @return Whether a drag is in progress */
	bool IsResizing() const
	{
		return bIsResizing;
	}

	//~ Begin SWidget Interface
	UNREALED_API virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	UNREALED_API virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	UNREALED_API virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	UNREALED_API virtual void OnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent) override;
	//~ End SWidget Interface

private:

	void EndResize();

	FSlateColor GetGripColor() const;

	FSimpleDelegate OnResizeStarted;
	FOnResized OnResized;
	FSimpleDelegate OnResizeEnded;

	FVector2f ResizeStartScreenPosition = FVector2f::ZeroVector;
	bool bIsResizing = false;
};
