// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/GaussianSplatEditorTools.h"

#include "GaussianSplatEditSession.h"
#include "GaussianSplatEditorEdMode.h"
#include "Tools/GaussianSplatEditorSelectionHelper.h"

#include "BaseBehaviors/ClickDragBehavior.h"
#include "BaseBehaviors/MouseHoverBehavior.h"
#include "CanvasItem.h"
#include "CanvasTypes.h"
#include "EditorModeManager.h"
#include "InteractiveToolManager.h"
#include "Math/Sphere.h"
#include "SceneManagement.h"
#include "ToolContextInterfaces.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(GaussianSplatEditorTools)

#define LOCTEXT_NAMESPACE "GaussianSplatEditorTools"

namespace GaussianSplatEditorToolsPrivate
{
	constexpr int32 ShiftModifierID = 1;
	constexpr int32 CtrlModifierID = 2;

	// Squared pixel distance from the first polygon point within which a click closes the polygon
	constexpr double PolySnapDistanceSq = 250.0;

	// Squared pixel distance the pointer must move before the lasso adds a point
	constexpr double LassoSpacingSq = 250.0;

	// Largest relative increase in hit distance the brush accepts; stops it falling through gaps between splats
	constexpr double PaintMaxDeviation = 0.15;

	// Trace radius scales for the brush hit, and for the retry that tells a gap from a surface further away
	constexpr float PaintTraceRadiusScale = 1.0f;
	constexpr float PaintGapTraceRadiusScale = 6.0f;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// UGaussianSplatEditorSelectionToolBase

void UGaussianSplatEditorSelectionToolBase::SetMode(UGaussianSplatEditorEdMode* InMode)
{
	Mode = InMode;
}

FText UGaussianSplatEditorSelectionToolBase::GetToolMessage() const
{
	return LOCTEXT("SelectionToolMessage", "Left-click to start the selection. Hold Shift to add to the selection, hold Ctrl to subtract from it. Esc cancels, or ends the tool.");
}

void UGaussianSplatEditorSelectionToolBase::Setup()
{
	using namespace GaussianSplatEditorToolsPrivate;

	Super::Setup();

	HoverBehavior = NewObject<UMouseHoverBehavior>();
	HoverBehavior->Modifiers.RegisterModifier(ShiftModifierID, FInputDeviceState::IsShiftKeyDown);
	HoverBehavior->Modifiers.RegisterModifier(CtrlModifierID, FInputDeviceState::IsCtrlKeyDown);
	HoverBehavior->Initialize(this);
	AddInputBehavior(HoverBehavior, this);

	ClickDragBehavior = NewObject<UClickDragInputBehavior>();
	ClickDragBehavior->Initialize(this);
	ClickDragBehavior->Modifiers.RegisterModifier(ShiftModifierID, FInputDeviceState::IsShiftKeyDown);
	ClickDragBehavior->Modifiers.RegisterModifier(CtrlModifierID, FInputDeviceState::IsCtrlKeyDown);
	AddInputBehavior(ClickDragBehavior, this);
}

void UGaussianSplatEditorSelectionToolBase::DrawHUD(FCanvas* Canvas, IToolsContextRenderAPI* RenderAPI)
{
	if (Clicks.IsEmpty())
	{
		return;
	}

	const FLinearColor Color = GetHUDColor();
	const double DPIScale = Canvas->GetDPIScale();

	for (int32 Index = 1; Index < Clicks.Num(); ++Index)
	{
		FCanvasLineItem LineItem(Clicks[Index - 1] / DPIScale, Clicks[Index] / DPIScale);
		LineItem.SetColor(Color);
		Canvas->DrawItem(LineItem);
	}

	const FVector2D EndPoint = IsShapeClosed() ? Clicks[0] : CurrentMousePos;
	FCanvasLineItem LineItem(Clicks.Last() / DPIScale, EndPoint / DPIScale);
	LineItem.SetColor(Color);
	Canvas->DrawItem(LineItem);
}

FInputRayHit UGaussianSplatEditorSelectionToolBase::CanBeginClickDragSequence(const FInputDeviceRay& PressPos)
{
	return FInputRayHit(TNumericLimits<float>::Max());
}

void UGaussianSplatEditorSelectionToolBase::OnClickPress(const FInputDeviceRay& PressPos)
{
	bSelecting = true;
}

void UGaussianSplatEditorSelectionToolBase::OnClickDrag(const FInputDeviceRay& DragPos)
{
	CurrentMousePos = DragPos.ScreenPosition;
	OnPointerMoved(DragPos);
}

void UGaussianSplatEditorSelectionToolBase::OnClickRelease(const FInputDeviceRay& ReleasePos)
{
	bSelecting = false;
}

void UGaussianSplatEditorSelectionToolBase::OnTerminateDragSequence()
{
	Clicks.Empty();
	bSelecting = false;
}

FInputRayHit UGaussianSplatEditorSelectionToolBase::BeginHoverSequenceHitTest(const FInputDeviceRay& PressPos)
{
	return FInputRayHit(TNumericLimits<float>::Max());
}

bool UGaussianSplatEditorSelectionToolBase::OnUpdateHover(const FInputDeviceRay& DevicePos)
{
	CurrentMousePos = DevicePos.ScreenPosition;
	OnPointerMoved(DevicePos);
	return true;
}

void UGaussianSplatEditorSelectionToolBase::OnUpdateModifierState(int ModifierID, bool bIsOn)
{
	using namespace GaussianSplatEditorToolsPrivate;

	if (ModifierID == ShiftModifierID)
	{
		bShiftToggle = bIsOn;
	}
	else if (ModifierID == CtrlModifierID)
	{
		bCtrlToggle = bIsOn;
	}
}

bool UGaussianSplatEditorSelectionToolBase::CanCurrentlyNestedCancel()
{
	return !Clicks.IsEmpty();
}

bool UGaussianSplatEditorSelectionToolBase::ExecuteNestedCancelCommand()
{
	OnTerminateDragSequence();
	return true;
}

FLinearColor UGaussianSplatEditorSelectionToolBase::GetHUDColor() const
{
	return FLinearColor::White;
}

TArray<FConvexVolume> UGaussianSplatEditorSelectionToolBase::GetSelectionConvexVolumes(FEditorViewportClient& ViewportClient) const
{
	return FGaussianSplatEditorSelectionHelper::BuildConvexVolumesFromPoints(Clicks, ViewportClient);
}

void UGaussianSplatEditorSelectionToolBase::FinalizeSelection()
{
	UGaussianSplatEditSession* EditSession = GetEditSession();
	FEditorViewportClient* ViewportClient = GetViewportClient();
	if (!EditSession || !ViewportClient)
	{
		return;
	}

	const TArray<FConvexVolume> ConvexVolumes = GetSelectionConvexVolumes(*ViewportClient);
	if (ConvexVolumes.IsEmpty())
	{
		return;
	}

	EGaussianSplatSelectionMode SelectionMode = GetSelectionMode();
	if (SelectionMode == EGaussianSplatSelectionMode::Replace)
	{
		EditSession->ClearSelection();
		SelectionMode = EGaussianSplatSelectionMode::Add;
	}

	// A concave shape is several convex pieces; each one only adds, or subtracts, its own splats
	for (const FConvexVolume& ConvexVolume : ConvexVolumes)
	{
		EditSession->SelectByConvexVolume(ConvexVolume, SelectionMode);
	}
}

EGaussianSplatSelectionMode UGaussianSplatEditorSelectionToolBase::GetSelectionMode() const
{
	if (bCtrlToggle)
	{
		return EGaussianSplatSelectionMode::Subtract;
	}
	return bShiftToggle ? EGaussianSplatSelectionMode::Add : EGaussianSplatSelectionMode::Replace;
}

UGaussianSplatEditSession* UGaussianSplatEditorSelectionToolBase::GetEditSession() const
{
	const UGaussianSplatEditorEdMode* EdMode = Mode.Get();
	return EdMode ? EdMode->GetEditSession() : nullptr;
}

FEditorViewportClient* UGaussianSplatEditorSelectionToolBase::GetViewportClient() const
{
	const UGaussianSplatEditorEdMode* EdMode = Mode.Get();
	const FEditorModeTools* ModeManager = EdMode ? EdMode->GetModeManager() : nullptr;
	if (!ModeManager)
	{
		return nullptr;
	}

	FEditorViewportClient* ViewportClient = ModeManager->GetFocusedViewportClient();
	return ViewportClient ? ViewportClient : ModeManager->GetHoveredViewportClient();
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// UGaussianSplatEditorToolBoxSelection

void UGaussianSplatEditorToolBoxSelection::OnClickPress(const FInputDeviceRay& PressPos)
{
	Super::OnClickPress(PressPos);

	// Corners in drawing order; 0 and 2 are the drag start and end
	Clicks = { PressPos.ScreenPosition, PressPos.ScreenPosition, PressPos.ScreenPosition, PressPos.ScreenPosition };
	CurrentMousePos = PressPos.ScreenPosition;
}

void UGaussianSplatEditorToolBoxSelection::OnClickDrag(const FInputDeviceRay& DragPos)
{
	Super::OnClickDrag(DragPos);

	if (Clicks.Num() != 4)
	{
		return;
	}

	Clicks[1].Y = DragPos.ScreenPosition.Y;
	Clicks[2] = DragPos.ScreenPosition;
	Clicks[3].X = DragPos.ScreenPosition.X;
}

void UGaussianSplatEditorToolBoxSelection::OnClickRelease(const FInputDeviceRay& ReleasePos)
{
	Super::OnClickRelease(ReleasePos);

	if (Clicks.Num() == 4)
	{
		if (Clicks[0] != Clicks[2])
		{
			FinalizeSelection();
		}
		else if (GetSelectionMode() == EGaussianSplatSelectionMode::Replace)
		{
			if (UGaussianSplatEditSession* EditSession = GetEditSession())
			{
				EditSession->ClearSelection();
			}
		}
	}

	Clicks.Empty();
}

TArray<FConvexVolume> UGaussianSplatEditorToolBoxSelection::GetSelectionConvexVolumes(FEditorViewportClient& ViewportClient) const
{
	return { FGaussianSplatEditorSelectionHelper::BuildConvexVolumeFromCoordinates(Clicks[0], Clicks[2], ViewportClient) };
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// UGaussianSplatEditorToolPolygonalSelection

FText UGaussianSplatEditorToolPolygonalSelection::GetToolMessage() const
{
	return LOCTEXT("PolygonToolMessage", "Left-click to add polygon points; click the first point to close the polygon. Hold Shift to add to the selection, hold Ctrl to subtract from it. Esc cancels, or ends the tool.");
}

void UGaussianSplatEditorToolPolygonalSelection::OnClickPress(const FInputDeviceRay& PressPos)
{
	Super::OnClickPress(PressPos);

	if (IsWithinSnap())
	{
		FinalizeSelection();
		Clicks.Empty();
	}
	else
	{
		Clicks.Add(PressPos.ScreenPosition);
	}
}

void UGaussianSplatEditorToolPolygonalSelection::OnPointerMoved(const FInputDeviceRay& DevicePos)
{
	if (IsWithinSnap())
	{
		CurrentMousePos = Clicks[0];
	}
}

FLinearColor UGaussianSplatEditorToolPolygonalSelection::GetHUDColor() const
{
	return IsWithinSnap() ? FLinearColor::Green : Super::GetHUDColor();
}

bool UGaussianSplatEditorToolPolygonalSelection::IsWithinSnap() const
{
	return Clicks.Num() > 2 && (CurrentMousePos - Clicks[0]).SquaredLength() <= GaussianSplatEditorToolsPrivate::PolySnapDistanceSq;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// UGaussianSplatEditorToolLassoSelection

void UGaussianSplatEditorToolLassoSelection::OnClickPress(const FInputDeviceRay& PressPos)
{
	Super::OnClickPress(PressPos);

	Clicks.Add(PressPos.ScreenPosition);
	CurrentMousePos = PressPos.ScreenPosition;
}

void UGaussianSplatEditorToolLassoSelection::OnClickDrag(const FInputDeviceRay& DragPos)
{
	Super::OnClickDrag(DragPos);

	if (!Clicks.IsEmpty() && (CurrentMousePos - Clicks.Last()).SquaredLength() >= GaussianSplatEditorToolsPrivate::LassoSpacingSq)
	{
		Clicks.Add(CurrentMousePos);
	}
}

void UGaussianSplatEditorToolLassoSelection::OnClickRelease(const FInputDeviceRay& ReleasePos)
{
	Super::OnClickRelease(ReleasePos);

	if (!Clicks.IsEmpty() && Clicks.Last() != ReleasePos.ScreenPosition)
	{
		Clicks.Add(ReleasePos.ScreenPosition);
	}

	if (Clicks.Num() > 1)
	{
		FinalizeSelection();
	}

	Clicks.Empty();
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// UGaussianSplatEditorToolPaintSelection

FText UGaussianSplatEditorToolPaintSelection::GetToolMessage() const
{
	return LOCTEXT("PaintToolMessage", "Left-click and drag to paint the selection. Hold Shift to add to the selection, hold Ctrl to subtract from it. Set the brush radius in the mode panel.");
}

void UGaussianSplatEditorToolPaintSelection::OnTick(float DeltaTime)
{
	Super::OnTick(DeltaTime);

	UpdateBrush();
}

void UGaussianSplatEditorToolPaintSelection::Render(IToolsContextRenderAPI* RenderAPI)
{
	Super::Render(RenderAPI);

	const UGaussianSplatEditorEdMode* EdMode = Mode.Get();
	if (bHasHit && EdMode)
	{
		DrawWireSphere(RenderAPI->GetPrimitiveDrawInterface(), HitLocation, FLinearColor::Red, EdMode->GetBrushRadius(), 32, SDPG_World);
	}
}

void UGaussianSplatEditorToolPaintSelection::OnClickPress(const FInputDeviceRay& PressPos)
{
	// Traced before the stroke starts, with the same gap handling as hovering
	PendingRay = PressPos.WorldRay;
	UpdateBrush();

	Super::OnClickPress(PressPos);

	// Replace clears the selection once per stroke, even if the press misses; the rest of the stroke adds to it
	EGaussianSplatSelectionMode SelectionMode = GetSelectionMode();
	if (SelectionMode == EGaussianSplatSelectionMode::Replace)
	{
		if (UGaussianSplatEditSession* EditSession = GetEditSession())
		{
			EditSession->ClearSelection();
		}
		SelectionMode = EGaussianSplatSelectionMode::Add;
	}
	Paint(SelectionMode);
}

void UGaussianSplatEditorToolPaintSelection::OnClickDrag(const FInputDeviceRay& DragPos)
{
	Super::OnClickDrag(DragPos);

	bPaintPending = true;
}

void UGaussianSplatEditorToolPaintSelection::OnClickRelease(const FInputDeviceRay& ReleasePos)
{
	PendingRay = ReleasePos.WorldRay;
	bPaintPending = true;
	UpdateBrush();

	Super::OnClickRelease(ReleasePos);
}

void UGaussianSplatEditorToolPaintSelection::OnPointerMoved(const FInputDeviceRay& DevicePos)
{
	// Traced once per tick, since moves can arrive faster than a trace completes
	PendingRay = DevicePos.WorldRay;
}

void UGaussianSplatEditorToolPaintSelection::UpdateBrush()
{
	if (PendingRay.IsSet())
	{
		TraceBrush(PendingRay.GetValue());
		PendingRay.Reset();
	}

	if (bPaintPending && bSelecting)
	{
		const EGaussianSplatSelectionMode SelectionMode = GetSelectionMode();
		Paint(SelectionMode == EGaussianSplatSelectionMode::Replace ? EGaussianSplatSelectionMode::Add : SelectionMode);
	}
	bPaintPending = false;
}

void UGaussianSplatEditorToolPaintSelection::TraceBrush(const FRay& Ray)
{
	using namespace GaussianSplatEditorToolsPrivate;

	const UGaussianSplatEditSession* EditSession = GetEditSession();

	FVector NewHitLocation;
	bHasHit = EditSession && EditSession->LineTraceSplat(Ray, PaintTraceRadiusScale, NewHitLocation);
	if (!bHasHit)
	{
		return;
	}

	const double NewDistance = FVector::Dist(NewHitLocation, Ray.Origin);
	if (LastHitDistance > 0.0)
	{
		const double Deviation = (NewDistance - LastHitDistance) / LastHitDistance;

		// While painting, keep the brush at its depth. Otherwise retry with a wider trace: if that stays near the
		// previous depth, the first trace went through a gap.
		FVector GapHitLocation;
		if (Deviation > PaintMaxDeviation && (bSelecting || (
			EditSession->LineTraceSplat(Ray, PaintGapTraceRadiusScale, GapHitLocation) &&
			(FVector::Dist(GapHitLocation, Ray.Origin) - LastHitDistance) / LastHitDistance <= PaintMaxDeviation)))
		{
			HitLocation = Ray.Origin + Ray.Direction * LastHitDistance;
			return;
		}
	}

	HitLocation = NewHitLocation;
	LastHitDistance = NewDistance;
}

void UGaussianSplatEditorToolPaintSelection::Paint(EGaussianSplatSelectionMode SelectionMode)
{
	UGaussianSplatEditSession* EditSession = GetEditSession();
	const UGaussianSplatEditorEdMode* EdMode = Mode.Get();
	if (bHasHit && EditSession && EdMode)
	{
		EditSession->SelectBySphere(FSphere(HitLocation, EdMode->GetBrushRadius()), SelectionMode);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// UGaussianSplatEditorToolBuilder

bool UGaussianSplatEditorToolBuilder::CanBuildTool(const FToolBuilderState& SceneState) const
{
	const UGaussianSplatEditorEdMode* EdMode = Mode.Get();
	return ToolClass && EdMode && EdMode->CanEditSplats();
}

UInteractiveTool* UGaussianSplatEditorToolBuilder::BuildTool(const FToolBuilderState& SceneState) const
{
	UGaussianSplatEditorSelectionToolBase* Tool = NewObject<UGaussianSplatEditorSelectionToolBase>(SceneState.ToolManager, ToolClass);
	Tool->SetMode(Mode.Get());
	return Tool;
}

#undef LOCTEXT_NAMESPACE
