// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "Engine/DeveloperSettings.h"
#include "ViewportGridSettings.generated.h"

/** How the viewport grid reacts to camera distance / ortho zoom. */
UENUM()
enum class EViewportGridMode : uint8
{
	/** Lines stay at the spacing you set. Lines fade out when they get too dense to read. */
	Fixed,
	/** When lines get too dense, the grid steps up: spacing is multiplied by Subdivisions (or 10 when Subdivisions is 1), and steps back down as you zoom in. */
	Stepping,
};

/** Stepping mode, perspective views: which distance decides when the grid steps up or down. */
UENUM()
enum class EViewportGridStepDistance : uint8
{
	/** Height of the camera above the grid. Orbiting or tilting toward the grid changes it, so the grid can step while the view barely changes. */
	CameraHeight,
	/** Distance from the camera to the grid at the center of the view (capped when looking near or above the horizon). Stays the same while orbiting around a point on the grid. */
	ViewCenter,
	/**
	 * Distance from the camera to whatever is at the center of the view (an object, the floor, or the grid). In viewports
	 * that orbit around a point (Alt+drag orbit mode), the orbit point instead. */
	FocusPoint,
};

/**
 * One full set of grid options. There is one set for the level editor and one for asset editors, and the viewport
 * Show > Grid menu saves a copy per editor type (UViewportGridSettings::EditorTypeOverrides).
 * Line thickness is Preferences-only: per-editor-type overrides never change it.
 */
USTRUCT()
struct FViewportGridOptions
{
	GENERATED_BODY()

	// Spacing and modes

	/** Perspective views. Fixed: the grid keeps its spacing. Stepping: the spacing grows and shrinks with camera distance. */
	UPROPERTY(EditAnywhere, config, Category = Grid)
	EViewportGridMode PerspectiveMode = EViewportGridMode::Stepping;

	/** Ortho views (Top, Front, Side...). The ortho grid always fills the whole view. */
	UPROPERTY(EditAnywhere, config, Category = Grid)
	EViewportGridMode OrthoMode = EViewportGridMode::Stepping;

	/** Distance between major grid lines, in cm. Any positive value. */
	UPROPERTY(EditAnywhere, config, Category = Grid, meta = (DisplayName = "Lines Every", ClampMin = "0.001", UIMin = "0.1", Units = "cm"))
	float LineSpacing = 100.0f;

	/** Number of cells between two major lines. 1 means no minor lines. E.g. Lines Every 0.1 with 3 subdivisions gives minor lines every 0.0333. */
	UPROPERTY(EditAnywhere, config, Category = Grid, meta = (ClampMin = "1", ClampMax = "1000", UIMax = "20"))
	int32 Subdivisions = 5;

	/** Perspective views in Fixed mode only: how far the grid extends from its origin in each direction, in cm. Ortho views ignore this and always fill the view. */
	UPROPERTY(EditAnywhere, config, Category = Grid, meta = (DisplayName = "Size (Perspective, Fixed)", ClampMin = "1", Units = "cm", EditCondition = "PerspectiveMode == EViewportGridMode::Fixed"))
	float Size = 50000.0f;

	/**
	 * Fades the whole grid (every line, origin lines included) from full strength (1) down to invisible (0). Only the
	 * strength changes: colors and fading work exactly as at 1.
	 */
	UPROPERTY(EditAnywhere, config, Category = Grid, meta = (DisplayName = "Grid Alpha", ClampMin = "0", ClampMax = "1"))
	float GridAlpha = 1.0f;

	/**
	 * Ortho views only: draw the grid behind objects lying exactly on its plane (e.g. a flat cloth pattern at Z=0), so they
	 * cover it. Off: the grid draws on top of them, so floors lying on the grid don't hide its lines.
	 */
	UPROPERTY(EditAnywhere, config, Category = Grid, meta = (DisplayName = "Ortho Grid Behind Objects"))
	bool bOrthoGridBehindObjects = false;

	// Lines

	/** Major line color. */
	UPROPERTY(EditAnywhere, config, Category = Lines, meta = (DisplayName = "Major Color"))
	FLinearColor MajorLineColor = FLinearColor(0.0f, 0.0f, 0.0f, 0.75f);

	/** Thickness of major lines, in screen pixels. */
	UPROPERTY(EditAnywhere, config, Category = Lines, meta = (DisplayName = "Major Thickness", ClampMin = "0", ClampMax = "10"))
	float MajorLineThickness = 1.3f;

	/** Minor line color. */
	UPROPERTY(EditAnywhere, config, Category = Lines, meta = (DisplayName = "Minor Color"))
	FLinearColor MinorLineColor = FLinearColor(0.572917f, 0.569303f, 0.569303f, 0.75f);

	/** Thickness of minor lines, in screen pixels. */
	UPROPERTY(EditAnywhere, config, Category = Lines, meta = (DisplayName = "Minor Thickness", ClampMin = "0", ClampMax = "10"))
	float MinorLineThickness = 0.8f;

	// Origin lines

	/** Draw bold lines along the grid's zero, colored by axis (X red, Y green, Z blue). */
	UPROPERTY(EditAnywhere, config, Category = "Origin Lines")
	bool bShowOriginLines = true;

	/** Perspective views: also draw the vertical (Z) origin line, straight up and down through the grid's zero. */
	UPROPERTY(EditAnywhere, config, Category = "Origin Lines", meta = (DisplayName = "Show Z Origin Line (Perspective)", EditCondition = "bShowOriginLines"))
	bool bShowVerticalOriginLine = false;

	/** Thickness of the origin (zero) lines, in screen pixels. */
	UPROPERTY(EditAnywhere, config, Category = "Origin Lines", meta = (DisplayName = "Origin Thickness", ClampMin = "0", ClampMax = "20", EditCondition = "bShowOriginLines"))
	float OriginLineThickness = 2.5f;

	/** 0 = full axis color, 1 = fully gray. Keeps the origin lines from fighting a placed coordinate axis gizmo. */
	UPROPERTY(EditAnywhere, config, Category = "Origin Lines", meta = (ClampMin = "0", ClampMax = "1", EditCondition = "bShowOriginLines"))
	float OriginDesaturation = 0.1f;

	/** Opacity of the origin lines. 1 = solid. */
	UPROPERTY(EditAnywhere, config, Category = "Origin Lines", meta = (ClampMin = "0", ClampMax = "1", EditCondition = "bShowOriginLines"))
	float OriginOpacity = 0.9f;

	// Fade

	/** Perspective only: fade the grid out with distance from the camera. */
	UPROPERTY(EditAnywhere, config, Category = Fade)
	bool bFadeWithDistance = true;

	/**
	 * Perspective Fixed mode: distance at which the whole grid has faded out, in cm. 0 = automatic, based on camera height
	 * above the grid. Stepping mode uses Fade Distance (Stepping) instead.
	 */
	UPROPERTY(EditAnywhere, config, Category = Fade, meta = (DisplayName = "Fade Distance (Fixed)", ClampMin = "0", Units = "cm", EditCondition = "bFadeWithDistance"))
	float FadeDistance = 50000.0f;

	/**
	 * Perspective Stepping mode: where the grid has faded out, as a multiple of the camera's height above the grid. It
	 * grows and shrinks with the camera, so the grid looks the same whether you're looking at a character, a building,
	 * or a whole map from far away.
	 */
	UPROPERTY(EditAnywhere, config, Category = Fade, meta = (DisplayName = "Fade Distance (Stepping)", ClampMin = "2", ClampMax = "2000", UIMax = "500", EditCondition = "bFadeWithDistance"))
	float SteppingFadeRange = 160.0f;

	// Background

	/**
	 * Use this background color for empty parts of the view (where nothing renders, e.g. a new empty map, or space in
	 * ortho views) in every view mode, instead of the editor's own color. Only the clear color changes, but auto
	 * exposure sees it, so the rest of the view can get brighter or darker. The sky (Show Environment) still covers it.
	 */
	UPROPERTY(EditAnywhere, config, Category = Background, meta = (DisplayName = "Custom Background Color"))
	bool bCustomBackgroundColor = false;

	UPROPERTY(EditAnywhere, config, Category = Background, meta = (EditCondition = "bCustomBackgroundColor"))
	FLinearColor BackgroundColor = FLinearColor(0.076712f, 0.07677f, 0.083333f, 1.0f);
};

/**
 * Settings for the editor viewport grid.
 * Shown in Editor Preferences > Level Editor > Viewport Grid.
 */
UCLASS(config = EditorPerProjectUserSettings, meta = (DisplayName = "Viewport Grid"), MinimalAPI)
class UViewportGridSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UViewportGridSettings();

	/**
	 * Replaces the engine's grid with the grid configured below, in every editor viewport.
	 * Takes effect immediately; the rest of this page does nothing while it is off.
	 */
	UPROPERTY(EditAnywhere, config, Category = "Viewport Grid", meta = (DisplayName = "Use New Viewport Grid"))
	bool bUseNewViewportGrid = false;

	/** Grid in the level editor viewports. */
	UPROPERTY(EditAnywhere, config, Category = "Level Editor", meta = (DisplayName = "Level Editor Grid"))
	FViewportGridOptions LevelEditorGrid;

	/** Grid in asset editor viewports (Skeletal Mesh, Static Mesh, Niagara, Blueprint...). Smaller and lighter by default. */
	UPROPERTY(EditAnywhere, config, Category = "Asset Editors", meta = (DisplayName = "Asset Editor Grid"))
	FViewportGridOptions AssetEditorGrid;

	/**
	 * Grid changes made from a viewport's toolbar (Show > Grid), saved per editor type (e.g. AnimationBlueprintEditor,
	 * StaticMeshEditor, LevelEditor). Every editor of that type uses its entry instead of the set above.
	 * Line thickness always comes from the sets above. Remove an entry, or use "Reset to Preferences", to go back.
	 */
	UPROPERTY(EditAnywhere, config, Category = "Per-Editor Overrides")
	TMap<FName, FViewportGridOptions> EditorTypeOverrides;

	/** Lines closer together than this on screen fade out (Fixed) or trigger a step (Stepping). In pixels. */
	UPROPERTY(EditAnywhere, config, Category = Advanced, meta = (ClampMin = "2", ClampMax = "64"))
	float MinLinePixelSpacing = 4.0f;

	/**
	 * Stepping mode, perspective views: which distance decides when the grid steps up or down.
	 * Steps cross-fade, so the grid never changes all at once.
	 */
	UPROPERTY(EditAnywhere, config, Category = Advanced, meta = (DisplayName = "Stepping Distance (Perspective)"))
	EViewportGridStepDistance StepDistance = EViewportGridStepDistance::CameraHeight;

	//~ UDeveloperSettings
	virtual FName GetContainerName() const override { return FName("Editor"); }
	virtual FName GetCategoryName() const override { return FName("LevelEditor"); }
	virtual FName GetSectionName() const override { return FName("ViewportGrid"); }
#if WITH_EDITOR
	virtual FText GetSectionText() const override;
	virtual FText GetSectionDescription() const override;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif
};
