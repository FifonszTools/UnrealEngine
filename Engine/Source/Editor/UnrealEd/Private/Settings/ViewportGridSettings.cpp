// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Settings/ViewportGridSettings.h"
#include "Editor.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ViewportGridSettings)

#define LOCTEXT_NAMESPACE "ViewportGridSettings"

UViewportGridSettings::UViewportGridSettings()
{
	LevelEditorGrid.LineSpacing = 500.0f;
	LevelEditorGrid.Subdivisions = 10;
	LevelEditorGrid.GridAlpha = 0.5f;

	AssetEditorGrid.PerspectiveMode = EViewportGridMode::Stepping;
	AssetEditorGrid.LineSpacing = 100.0f;
	AssetEditorGrid.Subdivisions = 5;
	AssetEditorGrid.Size = 30000.0f;
	AssetEditorGrid.FadeDistance = 30000.0f;
	AssetEditorGrid.MajorLineThickness = 0.8f;
	AssetEditorGrid.MinorLineThickness = 0.5f;
	AssetEditorGrid.OriginLineThickness = 1.5f;
	AssetEditorGrid.GridAlpha = 0.75f;
	// Asset previews often lie flat on the grid plane (e.g. Dataflow's 2D cloth view): keep them in front of the ortho grid.
	AssetEditorGrid.bOrthoGridBehindObjects = true;
}

#if WITH_EDITOR
FText UViewportGridSettings::GetSectionText() const
{
	return LOCTEXT("SectionText", "Viewport Grid");
}

FText UViewportGridSettings::GetSectionDescription() const
{
	return LOCTEXT("SectionDescription", "Size, subdivisions, colors and line thickness of the viewport grid. Off unless Use New Viewport Grid is ticked.");
}

void UViewportGridSettings::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (GEditor)
	{
		GEditor->RedrawAllViewports();
	}
}
#endif

#undef LOCTEXT_NAMESPACE
