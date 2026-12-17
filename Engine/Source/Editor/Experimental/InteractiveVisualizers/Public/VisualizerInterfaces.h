// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "BoxTypes.h"
#include "CanvasTypes.h"
#include "Containers/Array.h"
#include "FrameTypes.h"
#include "InputState.h"
#include "InteractiveGizmo.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"
#include "Internationalization/Text.h"

class IToolsContextRenderAPI;
class IToolsContextQueriesAPI;
class SWidget;

struct FConvexVolume;
struct FInputDeviceRay;

namespace UE::InteractiveVisualizers
{

enum class EPivotOriginMode : uint8;
class FTransformTarget;
class ITransformer;
class ISelector;

/** What a selector's hover overrides in the tool's arbitration, weakest first. */
enum class ESelectorHoverClaim : uint8
{
	None,

	/** The selected targets' selectors are not hovered, clicked or dragged. */
	OverSelectedTargets,

	/** As OverSelectedTargets, and the hover beats a gizmo under the cursor. */
	OverGizmos
};

/** Name used by the visualizer tool builder for registration with the tool manager. */
inline const FString VisualizerToolName = TEXT("VisualizerTool");

/**
 * IVisualizer is a generic interface for visualizing arbitrary kinds of objects and data.
 */
class IVisualizer
{
public:
	virtual ~IVisualizer() = default;

	virtual void Render(IToolsContextRenderAPI* RenderAPI) const = 0;
	virtual void DrawHUD(FCanvas* Canvas, IToolsContextRenderAPI* RenderAPI) const = 0;

	virtual FTransform GetTargetLocalToWorld() const = 0;									// local -> world
	virtual UE::Geometry::FAxisAlignedBox3d GetTargetBounds() const = 0;					// local space

	// Visualizers support handling of selection interactions by overriding this function.
	// The returned selector will be used to handle selection queries.
	virtual ISelector* GetSelector() { return nullptr; }
};

/**
 * ISelector is a generic interface to make a visualized object selectable.
 * Can provide a number of 'transform targets' in order to participate in interactive transforms.
 */
class ISelector
{
public:
	virtual ~ISelector() = default;

	/** Empties the current selection. */
	virtual void Clear() = 0;

	virtual bool HitTest(const FInputDeviceRay& ClickPos, const IToolsContextQueriesAPI* QueriesAPI) const = 0;
	virtual bool HandleClick(const FInputDeviceRay& ClickPos, const IToolsContextQueriesAPI* QueriesAPI) = 0;
	virtual bool HandleDelete() = 0;
	virtual bool HasSelection() const = 0;

	virtual UE::Geometry::FFrame3d GetSelectionFrame() const = 0;							// embedded in local space
	virtual UE::Geometry::FAxisAlignedBox3d GetSelectionBounds() const = 0;					// local space

	/**
	 *  Hover dispatch: UVisualizerTool calls these each frame while no other tool is active.
	 * The tool's outer BeginHoverSequenceHitTest always returns a hit; individual selectors gate
	 * via HoverHitTest so the tool can pick the best candidate without silencing the sequence.
	 */
	virtual FInputRayHit HoverHitTest(const FInputDeviceRay& Ray, const IToolsContextQueriesAPI* QueriesAPI) const { return FInputRayHit(); }
	virtual void OnHoverUpdate(const FInputDeviceRay& Ray, const IToolsContextQueriesAPI* QueriesAPI) {}
	virtual void OnHoverExit() {}

	/** Polled on every move and press: must not change state. */
	virtual ESelectorHoverClaim GetHoverClaim(const FInputDeviceRay& Ray, const IToolsContextQueriesAPI* QueriesAPI) const { return ESelectorHoverClaim::None; }

	/**
	 * Where a drag may begin. Defaults to the same pick hover and clicks use, so a selector that only
	 * drags needs nothing. Override to refuse a handle that acts on click instead: refusing keeps
	 * USingleClickOrDragInputBehavior from converting the gesture, so it resolves as a click on release
	 * rather than firing on press.
	 */
	virtual FInputRayHit DragHitTest(const FInputDeviceRay& Ray, const IToolsContextQueriesAPI* QueriesAPI) const
	{
		FInputRayHit Hit = HoverHitTest(Ray, QueriesAPI);
		if (!Hit.bHit && HitTest(Ray, QueriesAPI))
		{
			// Selectors that only implement the boolean hit test take part without a depth.
			Hit = FInputRayHit(0.0);
		}

		return Hit;
	}

	/** Hover is suspended for the duration of the gesture. Allow manipulation-time feedback. */
	virtual void OnTransformBegin() {}
	virtual void OnTransformEnd() {}

	/** Caption for whatever is hovered, or manipulated once a gesture starts. Read every frame, can track a drag. */
	virtual TOptional<FText> GetHoverToolTipText() const { return TOptional<FText>(); }

	// Frustum selection: the tool passes a selection frustum built from the marquee drag rectangle.
	//
	// Return true whenever this selector participates in marquee selection (i.e. its visualizer is
	// visible), even if the frustum hit nothing - an empty marquee should clear this selector's
	// selection, not fall through. Returning false hands the marquee to actor selection, which can
	// deselect the visualized component and tear down the visualizer mid-session.
	virtual bool HandleFrustumSelection(const FConvexVolume& SelectionFrustum, bool bAdd) { return false; }

	// Preview frustum selection: highlight elements that would be selected without committing.
	// Called each frame during a marquee drag. ClearFrustumSelectionPreview is called when the drag ends.
	// Selectors that override PreviewFrustumSelection should also override WantsFrustumSelectionPreview
	// to return true; it lets the marquee tools skip building a preview frustum each drag update when
	// no selector would consume it.
	virtual bool WantsFrustumSelectionPreview() const { return false; }
	virtual void PreviewFrustumSelection(const FConvexVolume& SelectionFrustum) {}
	virtual void ClearFrustumSelectionPreview() {}

	/** Selectors support interactive transforms by overriding this function. The override may provide an arbitrary number of transform targets. */
	virtual void EnumerateTransformTargets(TFunctionRef<void(const FTransformTarget&)>) const {}
};

/**
 * ITransformer is a generic interface to make a selection of a visualized object transformable.
 */
class ITransformer
{
public:
	virtual ~ITransformer() = default;

	struct FBeginParams
	{
		const UE::Geometry::FFrame3d Pivot;
		const bool bAltPressed;
	};

	/** Names the undo transaction UVisualizerTool opens around the whole gesture. */
	virtual FText GetTransactionLabel() const = 0;

	virtual void Begin(const FBeginParams& InParams) = 0;

	/** Every delta below arrives in the frame of the gizmo driving the gesture, not in world space. */
	virtual void ApplyTranslation(const FVector& InTranslation) = 0;
	virtual void ApplyRotation(const FQuat& InRotation) = 0;
	virtual void ApplyScale(const FVector& InScale) = 0;
	virtual void PostUpdate() {}
	virtual void End() = 0;

	/** Abandons the gesture. To be re-implemented if the transaction is not enough to track the state. */
	virtual void Cancel() {}
};

/**
 * FTransformTarget represents a limited amount of information about a 'transform target'
 * Specifically, the frame of this target relative to the frame of the selection target,
 * the bounds of this target in the space of the selection target, and a factory which can be
 * invoked to created a transformer instance.
 */
class FTransformTarget
{
public:
	TUniqueFunction<TSharedPtr<ITransformer>()> MakeTransformer;
	UE::Geometry::FFrame3d TargetFrame;														// embedded in local space
	UE::Geometry::FAxisAlignedBox3d TargetBounds;											// local space

	/**
	 * Unset leaves the tool's default full translate/rotate/scale gizmo in place; None asks for no gizmo at
	 * all. Either this or DragConstraintAxis also orients the gizmo from TargetFrame.
	 */
	TOptional<ETransformGizmoSubElements> GizmoSubElements;

	/** Local space. Unset lets a direct handle drag move freely in the screen plane. */
	TOptional<FVector> DragConstraintAxis;
};

} // UE::InteractiveVisualizers
