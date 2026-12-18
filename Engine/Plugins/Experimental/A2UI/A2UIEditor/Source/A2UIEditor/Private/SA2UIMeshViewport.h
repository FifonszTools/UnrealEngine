// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "IPreviewLODController.h"
#include "Misc/Attribute.h"
#include "SEditorViewport.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectPtr.h"
#include "Widgets/DeclarativeSyntaxSupport.h"

class FAdvancedPreviewScene;
class FEditorViewportClient;
class FJsonValue;
class IPreviewProfileController;
class SOverlay;
class SRichTextBlock;
class SWidget;
class UMeshComponent;
struct FToolMenuContext;

namespace UE::A2UI
{

class FA2UIMeshViewportClient;

/** Which asset editor's viewport toolbar a mesh viewport wears. */
enum class EA2UIMeshViewportToolbar : uint8
{
	/** The Static Mesh Editor's without transforms and snapping, as the preview mesh cannot be moved: camera, view modes, show flags, LOD, scalability, preview scene profile. */
	Mesh,
	/** The Material Editor's: camera, view modes, scalability, preview scene profile with its preview shape buttons. */
	Material,
	/** The Skeletal Mesh Editor's entries outside Persona: camera, view modes, show flags, the Skeletal Mesh menu (bones, local rotation axes), LOD, preview scene profile. */
	SkeletalMesh
};

/** How a skeletal mesh viewport draws the skeleton, as the Skeletal Mesh menu of its toolbar sets it. */
struct FA2UIMeshViewportSkeletonDrawing
{
	bool bShowBones = false;
	/** Every drawn bone's local rotation axes, not only those of selected bones (the preview selects none). */
	bool bShowAllLocalRotationAxes = false;
	/** 0 draws the axes as long as the bone's joint sphere, as the Skeletal Mesh Editor does. */
	float AxisLength = 0.0f;
	float AxisThickness = 0.0f;
};

/** A preview shape button asked for another asset; true when the owner took the path (by writing the bound asset). */
DECLARE_DELEGATE_RetVal_OneParam(bool, FOnA2UIMeshViewportAssetChosen, const FString&);

/**
 * A static or skeletal mesh in the editor's advanced preview scene (floor, sky and grid), orbited like an asset editor's
 * viewport, with its asset editor's statistics overlay (a skeletal mesh in its reference pose) and the Static Mesh
 * Editor's toolbar, the Material Editor's or the Skeletal Mesh Editor's. The mesh follows the AssetPath attribute: an
 * object path such as /Game/Meshes/Cube.Cube; the
 * Material Editor toolbar's preview shape buttons ask for another one through OnAssetChosen and show it themselves
 * when nobody takes it. Materials is an array of {slot, material, parameters {name: number or {r, g, b}}}: each
 * names a material slot of the mesh, the material to instance there and the parameter values to set; an entry without
 * a slot dresses every slot, as the Material Editor dresses its preview shape. ShowStats false drops the statistics
 * overlay.
 */
class SA2UIMeshViewport : public SEditorViewport, public IPreviewLODController
{
public:
	SLATE_BEGIN_ARGS(SA2UIMeshViewport)
		: _ShowStats(true)
		, _Toolbar(EA2UIMeshViewportToolbar::Mesh)
	{}
		SLATE_ATTRIBUTE(FString, AssetPath)
		SLATE_ATTRIBUTE(TSharedPtr<FJsonValue>, Materials)
		SLATE_ARGUMENT(bool, ShowStats)
		SLATE_ARGUMENT(EA2UIMeshViewportToolbar, Toolbar)
		SLATE_EVENT(FOnA2UIMeshViewportAssetChosen, OnAssetChosen)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

	/** The overlay lines, as rich text with the viewport text styles; set by the client every draw. */
	void SetOverlayText(const FText& Text);

	/** False without the statistics overlay, so the client skips describing the mesh. */
	bool IsShowingStats() const;

	/** How a skeletal mesh's skeleton is drawn over it; a static mesh ignores it. */
	const FA2UIMeshViewportSkeletonDrawing& GetSkeletonDrawing() const;
	FA2UIMeshViewportSkeletonDrawing& GetMutableSkeletonDrawing();

	//~ IPreviewLODController: INDEX_NONE is the automatic LOD, as the LOD menu spells it.
	virtual int32 GetCurrentLOD() const override;
	virtual bool IsLODSelected(int32 LODIndex) const override;
	virtual int32 GetLODCount() const override;
	virtual void SetLODLevel(int32 LODIndex) override;

protected:
	virtual TSharedRef<FEditorViewportClient> MakeEditorViewportClient() override;
	virtual void BindCommands() override;
	virtual TSharedPtr<SWidget> BuildViewportToolbar() override;
	virtual void PopulateViewportOverlays(TSharedRef<SOverlay> Overlay) override;
	virtual TSharedPtr<IPreviewProfileController> CreatePreviewProfileController() override;

private:
	void ShowMesh(const FString& InAssetPath);
	void ApplyMaterials(const TSharedPtr<FJsonValue>& InMaterials);
	TSharedPtr<SWidget> BuildMeshToolbar();
	TSharedPtr<SWidget> BuildMaterialToolbar();
	TSharedPtr<SWidget> BuildSkeletalMeshToolbar();
	FToolMenuContext MakeToolbarContext();
	void ChooseAsset(FString InAssetPath);
	bool IsShowingAsset(FString InAssetPath) const;
	void ChooseSelectedStaticMesh();
	bool IsShowingSelectedStaticMesh() const;

	TAttribute<FString> AssetPath;
	TAttribute<TSharedPtr<FJsonValue>> Materials;
	FOnA2UIMeshViewportAssetChosen OnAssetChosen;
	EA2UIMeshViewportToolbar Toolbar = EA2UIMeshViewportToolbar::Mesh;
	TArray<FString> PreviewShapePaths;
	FString ShownAssetPath;
	TSharedPtr<FJsonValue> AppliedMaterials;
	TSharedPtr<FAdvancedPreviewScene> PreviewScene;
	TSharedPtr<FA2UIMeshViewportClient> ViewportClient;
	TSharedPtr<SRichTextBlock> OverlayText;
	TObjectPtr<UMeshComponent> MeshComponent;
	int32 LODSelection = INDEX_NONE;
	bool bShowStats = true;
	FA2UIMeshViewportSkeletonDrawing SkeletonDrawing;
};

} // namespace UE::A2UI
