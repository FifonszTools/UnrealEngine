// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GaussianSplatEditorCommands.h"

#include "GaussianSplatEditorStyle.h"

#define LOCTEXT_NAMESPACE "GaussianSplatEditorCommands"

const FName FGaussianSplatEditorCommands::SelectionPalette(TEXT("GaussianSplatEditor_Selection"));

FGaussianSplatEditorCommands::FGaussianSplatEditorCommands()
	: TCommands<FGaussianSplatEditorCommands>(
		TEXT("GaussianSplatEditor"),
		LOCTEXT("ContextDescription", "Gaussian Splat Editor"),
		NAME_None,
		FGaussianSplatEditorStyle::GetStyleSetName())
{
}

void FGaussianSplatEditorCommands::RegisterCommands()
{
	UI_COMMAND(ObjectSelection, "Object", "Ends the active selection tool and clears the splat selection.", EUserInterfaceActionType::ToggleButton, FInputChord());
	UI_COMMAND(BoxSelection, "Marquee", "Selects splats inside a dragged rectangle.", EUserInterfaceActionType::ToggleButton, FInputChord());
	UI_COMMAND(PolygonalSelection, "Polygon", "Selects splats inside a polygon. Click to add points; click the first point to close it.", EUserInterfaceActionType::ToggleButton, FInputChord());
	UI_COMMAND(LassoSelection, "Lasso", "Selects splats inside a freehand shape.", EUserInterfaceActionType::ToggleButton, FInputChord());
	UI_COMMAND(PaintSelection, "Paint", "Selects splats with a sphere brush.", EUserInterfaceActionType::ToggleButton, FInputChord());
	UI_COMMAND(CancelSelection, "Cancel Selection", "Cancels the shape being drawn, or clears the selection if no shape is being drawn.", EUserInterfaceActionType::Button, FInputChord(EKeys::Escape));
	UI_COMMAND(InvertSelection, "Invert", "Selects every visible splat that is not selected, and deselects the rest.", EUserInterfaceActionType::Button, FInputChord());
	UI_COMMAND(HideSelected, "Hide", "Hides the selected splats. Takes effect on the asset when applied.", EUserInterfaceActionType::Button, FInputChord());
}

TMap<FName, TArray<TSharedPtr<FUICommandInfo>>> FGaussianSplatEditorCommands::GetToolCommands() const
{
	TMap<FName, TArray<TSharedPtr<FUICommandInfo>>> Commands;
	Commands.Add(SelectionPalette, TArray { ObjectSelection, BoxSelection, PolygonalSelection, LassoSelection, PaintSelection });
	return Commands;
}

#undef LOCTEXT_NAMESPACE
