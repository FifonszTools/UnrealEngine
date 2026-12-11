// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"
#include "Tools/LegacyEdModeWidgetHelpers.h"

#include "GaussianSplatEditorEdMode.generated.h"

class FGaussianSplatEditorViewModel;
class UGaussianSplatEditSession;

/** Editor mode of the Gaussian splat asset editor. Enables the transform gizmo and hosts the splat selection tools. */
UCLASS(Transient)
class UGaussianSplatEditorEdMode : public UBaseLegacyWidgetEdMode
{
	GENERATED_BODY()

public:
	static const FEditorModeID Id;

	UGaussianSplatEditorEdMode();

	/** Sets the view model whose preview component the tools edit */
	void SetViewModel(const TSharedPtr<FGaussianSplatEditorViewModel>& InViewModel);

	/** Returns the session holding the selection and pending visibility changes, or null if there is no edit session available */
	UGaussianSplatEditSession* GetEditSession() const { return EditSession; }

	/** Returns the number of splats whose visibility changes when the pending changes are applied. */
	int64 GetNumPendingChanges() const;

	/** Ends the active tool and applies the pending visibility changes to the asset as one undo step. Does nothing if none are pending. */
	void ApplyPendingChanges();

	/** Returns true if the selection tools can be used. Otherwise, if OutReason is not null, sets it to the reason. */
	bool CanEditSplats(FText* OutReason = nullptr) const;

	/** Gets the paint brush radius, in world units */
	float GetBrushRadius() const { return BrushRadius; }
	
	/** Sets the paint brush radius, in world units */
	void SetBrushRadius(float InBrushRadius) { BrushRadius = InBrushRadius; }

	/** Returns true while the paint selection tool is active. */
	bool IsPaintToolActive() const;

	/** Draws the asset's runtime data instead of the source preview, and ends the active tool. */
	void SetPreviewResult(bool bInPreviewResult);

	//~ Begin UEdMode interface
public:
	virtual void Enter() override;
	virtual void Exit() override;
	virtual void ModeTick(float DeltaTime) override;
	virtual TMap<FName, TArray<TSharedPtr<FUICommandInfo>>> GetModeCommands() const override;
	
protected:
	virtual void CreateToolkit() override;
	virtual void BindCommands() override;
	virtual void OnToolStarted(UInteractiveToolManager* Manager, UInteractiveTool* Tool) override;
	virtual void OnToolEnded(UInteractiveToolManager* Manager, UInteractiveTool* Tool) override;
	//~ End UEdMode interface

	//~ Begin ILegacyEdModeWidgetInterface interface
public:
	virtual bool ShouldDrawWidget() const override
	{
		return true;
	}
	//~ End ILegacyEdModeWidgetInterface interface

	//~ Begin ILegacyEdModeViewportInterface interface
public:
	virtual bool RequiresLegacyViewportInteractions() const override
	{
		return false;
	}
	//~ End ILegacyEdModeViewportInterface interface

private:
	/** Cancels the shape being drawn by the active tool, or clears the selection if nothing is being drawn. */
	void CancelActiveToolAction();

	/** Gets whether there is an active selection of splats */
	bool HasSelection() const;

	/** Inverts the current selection of splats */
	void InvertSelection();

	/** Hides the selected splats as one undo step */
	void HideSelected();

	/** Ends the active tool and clears the selection. Does nothing if no tool is active. */
	void EndActiveTool();

	/**
	 * Shows the source preview while splats can be edited and a tool is active or changes are pending, and forces the finest
	 * LOD while showing it or previewing the result. Clears the selection while no tool is active, and ends the active tool
	 * if splats cannot be edited.
	 */
	void UpdateEditView();

	/** Raised when the source preview of the splat being edited has changed */
	void OnSourcePreviewChanged();

	/** The gaussian splats editor view model using the ed mode */
	TWeakPtr<FGaussianSplatEditorViewModel> WeakViewModel;

	/** The edit session that the tool is manipulating */
	UPROPERTY()
	TObjectPtr<UGaussianSplatEditSession> EditSession;

	/** Paint brush radius in world units */
	float BrushRadius = 64.0f;

	/** Handle for OnSourcePreviewChanged */
	FDelegateHandle OnSourcePreviewChangedHandle;
};
