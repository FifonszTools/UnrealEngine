// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Input/Reply.h"
#include "Misc/Optional.h"
#include "Styling/SlateTypes.h"
#include "UObject/WeakObjectPtr.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class UGaussianSplatEditSession;
class UGaussianSplatEditorEdMode;

/** Panel of the Gaussian splat editor mode: brush settings, visibility actions and display options for the mode's edit session */
class SGaussianSplatEditorModePanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SGaussianSplatEditorModePanel) {}
		SLATE_ARGUMENT(TWeakObjectPtr<UGaussianSplatEditorEdMode>, Mode)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

private:
	UGaussianSplatEditSession* GetEditSession() const;

	bool CanEditSplats() const;
	bool HasSelectedVisibleSplats() const;
	bool HasWorkingHiddenSplats() const;
	bool HasPendingChanges() const;

	FText GetCannotEditText() const;
	EVisibility GetCannotEditVisibility() const;
	EVisibility GetBrushVisibility() const;
	FText GetApplyText() const;

	/** Visible while previewing the result with changes pending, since the result does not include them */
	EVisibility GetPreviewResultNoteVisibility() const;

	TOptional<float> GetBrushRadius() const;
	void SetBrushRadius(float Value);

	FReply ResetVisibility();
	FReply CropToSelection();
	FReply Apply();
	FReply Revert();

	TWeakObjectPtr<UGaussianSplatEditorEdMode> WeakMode;
};
