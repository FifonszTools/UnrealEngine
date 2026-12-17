// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "InteractiveTool.h"
#include "InteractiveToolBuilder.h"
#include "InteractiveToolManager.h"
#include "BaseBehaviors/BehaviorTargetInterfaces.h"
#include "BaseBehaviors/SingleClickOrDragBehavior.h"
#include "DataStorage/Handles.h"
#include "FrameTypes.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VisualizerInterfaces.h"
#include "VisualizerPivotModes.h"
#include "InteractiveToolQueryInterfaces.h"

#include "VisualizerTool.generated.h"

struct FConvexVolume;

class IAssetViewport;
class UTransformGizmo;
class UTransformProxy;
class UVisualizerToolGizmoSource;
class UVisualizerViewportOverlayContext;
class UWorld;
class SWidget;

/**
 * Single visualizer tool which handles presentation, selection, and simple transformation of visualized types.
 * The tool does not operate on a concrete target, instead it deals with a dynamic set of targets.
 * Targets are interacted with indirectly through interfaces registered by external systems.
 */
UCLASS(MinimalAPI)
class UVisualizerTool : public UInteractiveTool, public IClickBehaviorTarget, public IClickDragBehaviorTarget, public IInteractiveToolEditorGizmoAPI
{
	GENERATED_BODY()

	using IVisualizer = UE::InteractiveVisualizers::IVisualizer;
	using ISelector =  UE::InteractiveVisualizers::ISelector;
	using ESelectorHoverClaim = UE::InteractiveVisualizers::ESelectorHoverClaim;
	using ITransformer = UE::InteractiveVisualizers::ITransformer;
	using FTransformTarget = UE::InteractiveVisualizers::FTransformTarget;

	UE::InteractiveVisualizers::EPivotOrientationMode GetPivotOrientationMode() const;
	UE::InteractiveVisualizers::EPivotOriginMode GetPivotOriginMode() const;

private:

	/** UInteractiveTool Interface */
	virtual void Setup() override;
	virtual void Shutdown(EToolShutdownType ShutdownType) override;
	virtual void Render(IToolsContextRenderAPI* RenderAPI) override;
	virtual void DrawHUD(FCanvas* Canvas, IToolsContextRenderAPI* RenderAPI) override;
	virtual void OnTick(float DeltaTime) override;

	/** IClickBehaviorTarget Interface */
	virtual FInputRayHit IsHitByClick(const FInputDeviceRay& InClickPos) override;
	virtual void OnClicked(const FInputDeviceRay& InClickPos) override;

	/** IClickDragBehaviorTarget Interface */
	virtual FInputRayHit CanBeginClickDragSequence(const FInputDeviceRay& InPressPos) override;
	virtual void OnClickPress(const FInputDeviceRay& InPressPos) override;
	virtual void OnClickDrag(const FInputDeviceRay& InDragPos) override;
	virtual void OnClickRelease(const FInputDeviceRay& InReleasePos) override;
	virtual void OnTerminateDragSequence() override;

	/** Re-tests which selector is under the cursor and drives the hover enter/exit transitions. */
	void UpdateSelectorHover(const FInputDeviceRay& DevicePos);

	struct FSelectorHoverClaim
	{
		ISelector* Selector = nullptr;
		ESelectorHoverClaim Reach = ESelectorHoverClaim::None;
	};

	/** The strongest claim at Ray, with the selector making it. */
	FSelectorHoverClaim FindSelectorHoverClaim(const FInputDeviceRay& Ray) const;

	struct FHoverClaimant
	{
		ISelector* Selector = nullptr;
		TWeakObjectPtr<const UWorld> World;
	};

	static TArray<FHoverClaimant> HoverClaimants;

	/** Closest hover hit, or null. Selected targets' handles win over persistent visualizers, unless a selector claims. */
	ISelector* FindSelectorHoverHit(const FInputDeviceRay& Ray, const FSelectorHoverClaim& Claim, FInputRayHit& OutHit) const;

	/** Check if current viewport is in Game View mode */
	bool IsHoveredViewportInGameView() const;

	/** Drops hover and tooltip ownership only if it points at the destroyed visualizer's selector. */
	void ForgetDestroyedSelector(IVisualizer* DestroyedVisualizer);

	/** Selector owning the closest drag hit for a ray, or null when nothing is under it. */
	ISelector* FindSelectorDragHit(const FInputDeviceRay& Ray, FInputRayHit& OutHit) const;

	/** Empties every other selector, so at most one selector holds a selection at a time. */
	void ClearSelectionExcept(ISelector* KeepSelector);

	/** World-space axis the selection restricts translation to, when exactly one target asks for a single axis. */
	TOptional<FVector> GetSelectionConstraintAxis() const;

	/** Ends a direct handle drag, committing or discarding it. Safe to call when no drag is in progress. */
	void EndHandleDrag(bool bCancel);

	/** Cancels an in-progress gizmo drag and reverts its edit. No-op when no gizmo drag is active. */
	void CancelGizmoDrag();

	/** Cancels every active transformer, reverts the gesture's transaction and drops the transformers. */
	void CancelTransformers();

	/** IModifierToggleBehaviorTarget Interface */
	virtual void OnUpdateModifierState(int ModifierID, bool bIsOn) override;

	static constexpr int CancelModifierID = 1;

	/** Updates the transform gizmo frame. If bSilent is true, the update is performed without invoking any callbacks. */
	void UpdateGizmo(bool bSilent = false);

	/** Creates the gizmo and its source. Called once: the gizmo is reconfigured in place, never rebuilt. */
	void CreateGizmo();

	/** Sub-elements the current selection wants, defaulting to a full gizmo when nothing asks for less. */
	ETransformGizmoSubElements GetDesiredGizmoSubElements() const;

	/** Gizmo accessors. */
	void SetGizmoActiveTarget();
	bool HasGizmoActiveTarget() const;
	void SetGizmoVisibility(bool bVisible);
	bool IsGizmoVisible() const;

	/** Moves the gizmo. When bSilent is true the move does not run the tool's transform handlers. */
	void SetGizmoTransform(const FTransform& NewTransform, bool bSilent);

	/** IInteractiveToolEditorGizmoAPI Interface */
	virtual bool GetAllowStandardEditorGizmos() override;

	/** Transform Handlers: */
	void BeginTransform(UTransformProxy* Proxy);
	void UpdateTransform(UTransformProxy* Proxy, FTransform Transform);
	void EndTransform(UTransformProxy* Proxy);

	/**
	 * Commits or reverts the gesture's undo transaction. Cancelling reverts every object/property the gesture touched.
	 * Safe to call when none was opened.
	 */
	void CloseTransaction(bool bCancel);

	/** One transaction spans the whole gesture, however many transformers it drives. */
	bool bTransactionOpen = false;

	/** Set in BeginTransform, updated each frame in UpdateTransform, reset in EndTransform. */
	TOptional<FTransform> LastProxyTransform;

	/** Each transformer with its target-space pivot, handed to ITransformer::Begin. */
	TArray<TPair<TSharedPtr<ITransformer>, UE::Geometry::FFrame3d>> Transformers;

	/** Deferred to OnTick: TEDS observers cannot rebuild the gizmo from inside a query callback. */
	bool bTransformGizmoDirty = false;

	/** Refreshed by UpdateGizmo, so the standard-gizmo query does not run a TEDS query per call. */
	bool bHasActiveSelection = false;

	/** State for dragging a selector handle directly. Presence means a drag is in progress. */
	struct FHandleDragState
	{
		FTransform InitialTransform;		// proxy transform at drag start, the base every offset applies to
		TOptional<FVector> ConstraintAxis;	// world space; unset falls back to screen-plane motion
		double InitialAxisParameter = 0.0;	// where along the axis the grab landed, so the handle does not jump
		TOptional<FVector> PlaneOrigin;		// first intersection, for the unconstrained fallback
	};
	TOptional<FHandleDragState> HandleDragState;

	/** Click target held weakly between press and release; selector identity is checked before use. */
	ISelector* PendingClickSelector = nullptr;
	TWeakPtr<IVisualizer> PendingClickVisualizer;

	/** Selector that currently owns hover (received OnHoverUpdate last frame). Null when idle and also throughout a drag. */
	ISelector* HoverOwner = nullptr;

	/** Selector whose caption is shown. Follows HoverOwner, except when null during drag. */
	ISelector* ToolTipOwner = nullptr;

	/** Creates the overlay on demand; OnTick destroys it once ownership is released. */
	void SetToolTipOwner(ISelector* InOwner);

	/** Does nothing when no host supplies an overlay context. */
	void CreateToolTipOverlay();
	void DestroyToolTipOverlay();

	/** Polled every frame by the overlay widget. */
	FText GetHoverToolTipText() const;

	UVisualizerViewportOverlayContext* GetViewportOverlayContext() const;

	TSharedPtr<SWidget> ToolTipOverlay;

	/** Tool State: */

	// Owns the whole left-button gesture: a click selects, and moving past the threshold turns the same
	// press into a handle drag, so manipulation needs no preceding selection click.
	UPROPERTY()
	TObjectPtr<USingleClickOrDragInputBehavior> ClickOrDragBehavior = nullptr;

	UPROPERTY()
	TObjectPtr<UTransformProxy> TransformProxy = nullptr;

	// The gizmo, along with the source that configures it. The gizmo re-reads its mode and axes from the source every tick.
	UPROPERTY()
	TObjectPtr<UTransformGizmo> TransformGizmo = nullptr;

	UPROPERTY()
	TObjectPtr<UVisualizerToolGizmoSource> GizmoSource = nullptr;

	bool bGizmoBuilderRegistered = false;

	/** Weak: this always-on tool must not keep a dying PIE or preview world alive. */
	TWeakObjectPtr<UWorld> ToolWorld;

	/** TEDS-related State: */

	FDelegateHandle OnEditorDataStorageFeaturesEnabledHandle;
	UE::Editor::DataStorage::QueryHandle ROVisualizerQuery = UE::Editor::DataStorage::InvalidQueryHandle;
	UE::Editor::DataStorage::QueryHandle RWVisualizerQuery = UE::Editor::DataStorage::InvalidQueryHandle;
	UE::Editor::DataStorage::QueryHandle ROPersistentVisualizerQuery = UE::Editor::DataStorage::InvalidQueryHandle;
	UE::Editor::DataStorage::QueryHandle CreateVisualizerObserverQuery = UE::Editor::DataStorage::InvalidQueryHandle;
	UE::Editor::DataStorage::QueryHandle DestroyVisualizerObserverQuery = UE::Editor::DataStorage::InvalidQueryHandle;
	UE::Editor::DataStorage::QueryHandle DestroyPersistentVisualizerObserverQuery = UE::Editor::DataStorage::InvalidQueryHandle;

	/** TEDS Helpers: */

	// These execute a TEDS query and invoke the provided callback for all
	// Visualizers/Selectors/Transformers associated with the same UWorld as this tool.
	// The persistent-selector helpers and ForEachVisualizer also visit FITFPersistentVisualizerColumn.
	void ForEachVisualizer(TFunction<void(const IVisualizer* Visualizer)> Callback) const;
	void ForEachSelector(TFunction<void(ISelector* Selector)> Callback) const;
	void ForEachPersistentSelector(TFunction<void(ISelector* Selector)> Callback) const;
	void ForEachSelectorWithVisualizer(TFunction<void(ISelector* Selector, const TSharedPtr<IVisualizer>& Visualizer)> Callback) const;
	void ForEachPersistentSelectorWithVisualizer(TFunction<void(ISelector* Selector, const TSharedPtr<IVisualizer>& Visualizer)> Callback) const;
	void ForEachTransformer(TFunction<void(ITransformer* Transformer, const UE::Geometry::FFrame3d& Frame)> Callback) const;

public:

	/** Only added selectors are asked for hover claims, by the tools of World. Remove before the selector is destroyed. */
	static INTERACTIVEVISUALIZERS_API void AddHoverClaimant(ISelector& Selector, const UWorld* World);
	static INTERACTIVEVISUALIZERS_API void RemoveHoverClaimant(ISelector& Selector);

	void SetToolWorld(UWorld* InWorld);

	/** Null once the world the tool was built against has gone. */
	INTERACTIVEVISUALIZERS_API UWorld* GetToolWorld() const;

	/** True if any current selector wants marquee-select previews (see ISelector::WantsFrustumSelectionPreview). */
	INTERACTIVEVISUALIZERS_API bool WantsFrustumSelectPreview() const;

	/**
	 * Called by the editor's marquee select to perform frustum selection on visualizer selectors.
	 * Callers are expected to wrap this in an undo transaction (the drag tools use "Marquee Select").
	 */
	INTERACTIVEVISUALIZERS_API bool HandleFrustumSelect(const FConvexVolume& InFrustum, bool bAdd);

	/** Ortho-viewport equivalent of HandleFrustumSelect */
	INTERACTIVEVISUALIZERS_API bool HandleBoxSelect(const FBox& InBox, bool bAdd);

	/** Called each frame during a marquee drag to preview which elements would be selected. */
	INTERACTIVEVISUALIZERS_API void PreviewFrustumSelect(const FConvexVolume& InFrustum);

	/** Ortho-viewport equivalent of PreviewFrustumSelect */
	INTERACTIVEVISUALIZERS_API void PreviewBoxSelect(const FBox& InBox);

	/** Called when a marquee drag ends or is cancelled to clear the preview highlights. */
	INTERACTIVEVISUALIZERS_API void ClearFrustumSelectPreview();
};

UCLASS(MinimalAPI, Transient)
class UVisualizerToolBuilder : public UInteractiveToolBuilder
{
	GENERATED_BODY()

public:

	inline static const FString ToolName = UE::InteractiveVisualizers::VisualizerToolName;

	virtual bool CanBuildTool(const FToolBuilderState& SceneState) const override { return true; }

	virtual UInteractiveTool* BuildTool(const FToolBuilderState& SceneState) const override;
};
