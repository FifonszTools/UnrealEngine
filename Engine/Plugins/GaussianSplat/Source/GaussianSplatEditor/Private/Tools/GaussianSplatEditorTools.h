// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "BaseBehaviors/BehaviorTargetInterfaces.h"
#include "ConvexVolume.h"
#include "GaussianSplatEditMasks.h"
#include "InteractiveTool.h"
#include "InteractiveToolBuilder.h"
#include "InteractiveToolQueryInterfaces.h"
#include "Math/Ray.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"
#include "Templates/SubclassOf.h"
#include "UObject/WeakObjectPtr.h"

#include "GaussianSplatEditorTools.generated.h"

class FEditorViewportClient;
class UClickDragInputBehavior;
class UGaussianSplatEditSession;
class UGaussianSplatEditorEdMode;
class UMouseHoverBehavior;

/**
 * Base of the splat selection tools. Tracks the pointer and the Shift (add) and Ctrl (subtract) modifiers, 
 * draws the shape being entered and applies it to the mode's edit session.
 */
UCLASS(Abstract)
class UGaussianSplatEditorSelectionToolBase : public UInteractiveTool, public IClickDragBehaviorTarget, public IHoverBehaviorTarget, public IInteractiveToolNestedAcceptCancelAPI
{
	GENERATED_BODY()

public:
	/** Sets the mode that supplies the edit session and viewport. Called by the builder before Setup. */
	void SetMode(UGaussianSplatEditorEdMode* InMode);

	/* Returns the instructions shown in the status bar while the tool is active. */
	virtual FText GetToolMessage() const;

	//~ Begin UInteractiveTool interface
	virtual void Setup() override;
	virtual void DrawHUD(FCanvas* Canvas, IToolsContextRenderAPI* RenderAPI) override;
	//~ End UInteractiveTool interface

	//~ Begin IClickDragBehaviorTarget interface
	virtual FInputRayHit CanBeginClickDragSequence(const FInputDeviceRay& PressPos) override;
	virtual void OnClickPress(const FInputDeviceRay& PressPos) override;
	virtual void OnClickDrag(const FInputDeviceRay& DragPos) override;
	virtual void OnClickRelease(const FInputDeviceRay& ReleasePos) override;
	virtual void OnTerminateDragSequence() override;
	//~ End IClickDragBehaviorTarget interface

	//~ Begin IHoverBehaviorTarget interface
	virtual FInputRayHit BeginHoverSequenceHitTest(const FInputDeviceRay& PressPos) override;
	virtual void OnBeginHover(const FInputDeviceRay& DevicePos) override { OnUpdateHover(DevicePos); }
	virtual bool OnUpdateHover(const FInputDeviceRay& DevicePos) override;
	virtual void OnEndHover() override {}
	virtual void OnUpdateModifierState(int ModifierID, bool bIsOn) override;
	//~ End IHoverBehaviorTarget interface

	//~ Begin IInteractiveToolNestedAcceptCancelAPI interface
	virtual bool SupportsNestedCancelCommand() override { return true; }
	virtual bool CanCurrentlyNestedCancel() override;
	virtual bool ExecuteNestedCancelCommand() override;
	//~ End IInteractiveToolNestedAcceptCancelAPI interface

protected:
	/** Called after CurrentMousePos changes on hover or drag. DevicePos is the pointer that moved. */
	virtual void OnPointerMoved(const FInputDeviceRay& DevicePos) {}

	/** Returns the color of the shape outline. */
	virtual FLinearColor GetHUDColor() const;

	/** Returns true if the outline ends at the first point instead of the pointer. */
	virtual bool IsShapeClosed() const { return false; }

	/** Returns the world-space volumes covered by Clicks. Empty if the shape cannot be used. */
	virtual TArray<FConvexVolume> GetSelectionConvexVolumes(FEditorViewportClient& ViewportClient) const;

	/** Applies the volumes of the current shape to the mode's edit session, combined by the modifier keys. */
	void FinalizeSelection();

	/** Returns Subtract while Ctrl is held, Add while Shift is held, otherwise Replace. */
	EGaussianSplatSelectionMode GetSelectionMode() const;

	/** Returns the mode's edit session, or null. */
	UGaussianSplatEditSession* GetEditSession() const;

	/** Returns the viewport the tool is used in, or null. */
	FEditorViewportClient* GetViewportClient() const;

	UPROPERTY()
	TObjectPtr<UClickDragInputBehavior> ClickDragBehavior;

	UPROPERTY()
	TObjectPtr<UMouseHoverBehavior> HoverBehavior;

	TWeakObjectPtr<UGaussianSplatEditorEdMode> Mode;

	/** Points of the shape being entered, in viewport pixels */
	TArray<FVector2D> Clicks;

	FVector2D CurrentMousePos = FVector2D::ZeroVector;

	bool bSelecting = false;
	bool bShiftToggle = false;
	bool bCtrlToggle = false;
};

/** Selects the splats inside a dragged screen rectangle */
UCLASS(meta = (DisplayName = "Marquee"))
class UGaussianSplatEditorToolBoxSelection : public UGaussianSplatEditorSelectionToolBase
{
	GENERATED_BODY()

public:
	virtual void OnClickPress(const FInputDeviceRay& PressPos) override;
	virtual void OnClickDrag(const FInputDeviceRay& DragPos) override;
	virtual void OnClickRelease(const FInputDeviceRay& ReleasePos) override;

protected:
	virtual bool IsShapeClosed() const override { return true; }
	virtual TArray<FConvexVolume> GetSelectionConvexVolumes(FEditorViewportClient& ViewportClient) const override;
};

/** Selects the splats inside a polygon entered one click per point, closed by clicking near the first point */
UCLASS(meta = (DisplayName = "Polygon"))
class UGaussianSplatEditorToolPolygonalSelection : public UGaussianSplatEditorSelectionToolBase
{
	GENERATED_BODY()

public:
	virtual FText GetToolMessage() const override;
	virtual void OnClickPress(const FInputDeviceRay& PressPos) override;

protected:
	virtual void OnPointerMoved(const FInputDeviceRay& DevicePos) override;
	virtual FLinearColor GetHUDColor() const override;

private:
	bool IsWithinSnap() const;
};

/** Selects the splats inside a freehand shape drawn while the button is held */
UCLASS(meta = (DisplayName = "Lasso"))
class UGaussianSplatEditorToolLassoSelection : public UGaussianSplatEditorSelectionToolBase
{
	GENERATED_BODY()

public:
	virtual void OnClickPress(const FInputDeviceRay& PressPos) override;
	virtual void OnClickDrag(const FInputDeviceRay& DragPos) override;
	virtual void OnClickRelease(const FInputDeviceRay& ReleasePos) override;
};

/** Selects the splats inside a sphere brush placed on the splat under the pointer */
UCLASS(meta = (DisplayName = "Paint"))
class UGaussianSplatEditorToolPaintSelection : public UGaussianSplatEditorSelectionToolBase
{
	GENERATED_BODY()

public:
	virtual FText GetToolMessage() const override;
	virtual void Render(IToolsContextRenderAPI* RenderAPI) override;
	virtual void DrawHUD(FCanvas* Canvas, IToolsContextRenderAPI* RenderAPI) override {}
	virtual void OnClickPress(const FInputDeviceRay& PressPos) override;
	virtual void OnClickDrag(const FInputDeviceRay& DragPos) override;
	virtual void OnClickRelease(const FInputDeviceRay& ReleasePos) override;

protected:
	virtual void OnTick(float DeltaTime) override;
	virtual void OnPointerMoved(const FInputDeviceRay& DevicePos) override;

private:
	/** Traces the latest pointer ray and, while painting, applies the brush there */
	void UpdateBrush();

	/** Places the brush on the splat hit by Ray */
	void TraceBrush(const FRay& Ray);

	void Paint(EGaussianSplatSelectionMode SelectionMode);

	/** Latest pointer ray not yet traced */
	TOptional<FRay> PendingRay;

	/** Location of the last accepted hit */
	FVector HitLocation = FVector::ZeroVector;

	/** Distance from the ray origin to the last accepted hit; 0 until the first hit */
	double LastHitDistance = 0.0;

	/** Indicates that the last line trace hit a splat */
	bool bHasHit = false;

	/** Set when the pointer moved while painting, so the next update paints */
	bool bPaintPending = false;
};

/** Builds one selection tool class for the splat editor mode. Tools can only be built while the mode can edit splats. */
UCLASS()
class UGaussianSplatEditorToolBuilder : public UInteractiveToolBuilder
{
	GENERATED_BODY()

public:
	//~ Begin UInteractiveToolBuilder interface
	virtual bool CanBuildTool(const FToolBuilderState& SceneState) const override;
	virtual UInteractiveTool* BuildTool(const FToolBuilderState& SceneState) const override;
	//~ End UInteractiveToolBuilder interface

	UPROPERTY()
	TSubclassOf<UGaussianSplatEditorSelectionToolBase> ToolClass;

	TWeakObjectPtr<UGaussianSplatEditorEdMode> Mode;
};
