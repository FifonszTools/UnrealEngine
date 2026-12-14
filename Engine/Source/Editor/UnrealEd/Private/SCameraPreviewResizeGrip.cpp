// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SCameraPreviewResizeGrip.h"

#include "InputCoreTypes.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "Layout/Geometry.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateColor.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"

#define LOCTEXT_NAMESPACE "CameraPreviewResizeGrip"

void SCameraPreviewResizeGrip::Construct(const FArguments& InArgs)
{
	OnResizeStarted = InArgs._OnResizeStarted;
	OnResized = InArgs._OnResized;
	OnResizeEnded = InArgs._OnResizeEnded;

	SetCursor(EMouseCursor::ResizeSouthEast);
	SetToolTipText(LOCTEXT("ResizeGripToolTip", "Drag to resize the camera previews. They all share the Preview Size setting."));

	constexpr float GripSize = 12.0f;
	ChildSlot
	[
		SNew(SBox)
		.WidthOverride(GripSize)
		.HeightOverride(GripSize)
		[
			SNew(SImage)
			.Image(FAppStyle::GetBrush("WhiteBrush"))
			.ColorAndOpacity(this, &SCameraPreviewResizeGrip::GetGripColor)
		]
	];
}

FReply SCameraPreviewResizeGrip::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
	{
		return FReply::Unhandled();
	}

	bIsResizing = true;
	ResizeStartScreenPosition = MouseEvent.GetScreenSpacePosition();
	OnResizeStarted.ExecuteIfBound();
	return FReply::Handled().CaptureMouse(SharedThis(this));
}

FReply SCameraPreviewResizeGrip::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (!bIsResizing || !HasMouseCapture())
	{
		return FReply::Unhandled();
	}

	// The grip moves with the preview, so the drag is measured in screen space from its start
	const float LayoutScale = FMath::Max(MyGeometry.GetAccumulatedLayoutTransform().GetScale(), UE_KINDA_SMALL_NUMBER);
	OnResized.ExecuteIfBound((MouseEvent.GetScreenSpacePosition() - ResizeStartScreenPosition) / LayoutScale);
	return FReply::Handled();
}

FReply SCameraPreviewResizeGrip::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (!bIsResizing || MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
	{
		return FReply::Unhandled();
	}

	EndResize();
	return FReply::Handled().ReleaseMouseCapture();
}

void SCameraPreviewResizeGrip::OnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent)
{
	EndResize();
}

void SCameraPreviewResizeGrip::EndResize()
{
	if (bIsResizing)
	{
		bIsResizing = false;
		OnResizeEnded.ExecuteIfBound();
	}
}

FSlateColor SCameraPreviewResizeGrip::GetGripColor() const
{
	const float Opacity = (bIsResizing || IsHovered()) ? 0.9f : 0.35f;
	return FLinearColor::White.CopyWithNewOpacity(Opacity);
}

#undef LOCTEXT_NAMESPACE
