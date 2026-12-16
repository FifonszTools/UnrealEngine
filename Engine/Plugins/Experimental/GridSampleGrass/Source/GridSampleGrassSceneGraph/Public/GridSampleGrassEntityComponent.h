// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Assets/AssetTypes.h"
#include "Component.h"
#include "Entity.h"
#include "Containers/Ticker.h"
#include "Components/ActorComponent.h"
#include "GridSampleGrassExclusion.h"
#include "GridSampleGrassPreset.h"
#include "UpdateConnector.h"
#include "UObject/UnrealType.h"
#include "GridSampleGrass.grid_sample_grass_preset.gen.h"
#include "GridSampleGrass.grid_sample_grass_component.gen.h"
#include "GridSampleGrass.grid_sample_grass_exclusion_shape.gen.h"
#include "GridSampleGrass.grid_sample_grass_tuning.gen.h"
#include "GridSampleGrass.grid_sample_grass_outline.gen.h"
#include "GridSampleGrassEntityComponent.generated.h"

namespace UE::RenderCore { struct FOnRenderingAvailableRegistration; }

USTRUCT(MinimalAPI)
struct FGridSampleGrassEntityOutline
{
	GENERATED_BODY()

	/** Closed outline in the entity's local XY plane. Empty restores the automatic rectangle. */
	UPROPERTY(EditAnywhere, Category = "Outline", meta = (DisplayName = "Points (cm)"))
	TArray<FVector2D> Points;

	/** Use smooth curves between the control points instead of straight edges. */
	UPROPERTY(EditAnywhere, Category = "Outline")
	bool bSmooth = false;

	GRIDSAMPLEGRASSSCENEGRAPH_API void Sample(TArray<FVector2D>& OutPoints, int32 SamplesPerSegment) const;
};

UCLASS(MinimalAPI, Transient)
class UGridSampleGrassOutlineComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	virtual bool IsEditorOnly() const override { return true; }
};

/** Stands for one further piece of a grass entity's mesh, so each piece can be its own patch in the grass field. */
UCLASS(MinimalAPI, Transient)
class UGridSampleGrassPieceSource : public UObject
{
	GENERATED_BODY()
};

namespace verse
{
class mesh_component;
}

namespace GridSampleGrassSceneGraph
{
	bool IsGrassEnabled();

	// Observe known meshes directly, with a slower scan for changes to the subtree or mesh assets.
	class FMeshObserver
	{
	public:
		FMeshObserver() = default;
		~FMeshObserver() { Stop(); }
		FMeshObserver(const FMeshObserver&) = delete;
		FMeshObserver& operator=(const FMeshObserver&) = delete;
		void Start(verse::component* InOwner, bool bInIncludeDescendants, FSimpleDelegate InRefresh);
		void Stop();
		bool IsActive() const { return PollTickerHandle.IsValid(); }
		struct FMeshSubscription
		{
			TWeakObjectPtr<verse::mesh_component> Mesh;
			FDelegateHandle EnabledChangedHandle;
			int32 RenderCheckIndex = INDEX_NONE;
			TOptional<FTransform> RenderTransform;
		};

		TConstArrayView<FMeshSubscription> GetMeshes() const
		{
			return Meshes;
		}
		/** The meshes that give grass and exclusions their shape. Hidden helpers such as collision boxes do not count, the shape follows what can be seen. */
		void GatherVisibleMeshes(TArray<GridSampleGrassExclusion::FMeshInstance>& OutMeshes) const;

	private:
		void Scan();
		struct FRenderCheck
		{
			TWeakObjectPtr<verse::mesh_component> Mesh;
			FMeshObserver* Observer;
			FMeshSubscription* Subscription;
			bool bHadRenderOverride;
		};
		static bool UpdateRenderOverrides(const verse::mesh_component& Mesh, FMeshSubscription& Subscription);
		static bool TickRenderOverrides(float DeltaSeconds);
		static TArray<FRenderCheck> RenderChecks;
		static FTSTicker::FDelegateHandle RenderTickerHandle;
		uint64 LastRenderCheck = 0;
		void ClearSubscriptions();
		TWeakObjectPtr<verse::component> Owner;
		bool bIncludeDescendants = false;
		FSimpleDelegate Refresh;
		FTSTicker::FDelegateHandle PollTickerHandle;
		TArray<FMeshSubscription> Meshes;
		TArray<FUpdateConnectorWeak> TransformSources;
		FUpdateConnector ChangeSignal;
		FUpdateConnector UpdateConnector;
	};
}

namespace verse
{
class transform_component;

class grid_sample_grass_preset : public asset
{
	GRID_SAMPLE_GRASS_PRESET_BODY();

public:
	GRIDSAMPLEGRASSSCENEGRAPH_API virtual UClass* GetAssetStaticClass() const override;
};

class grid_sample_grass_component : public component
{
	GRID_SAMPLE_GRASS_COMPONENT_DEF();

public:
	GRIDSAMPLEGRASSSCENEGRAPH_API virtual void OnInitializedInternal() override;
	GRIDSAMPLEGRASSSCENEGRAPH_API virtual void OnUninitializingInternal() override;
	GRIDSAMPLEGRASSSCENEGRAPH_API virtual void OnAddedToSceneInternal() override;
	GRIDSAMPLEGRASSSCENEGRAPH_API virtual void OnRemovingFromSceneInternal() override;
	GRIDSAMPLEGRASSSCENEGRAPH_API virtual void BeginDestroy() override;
	GRIDSAMPLEGRASSSCENEGRAPH_API void RefreshGrass();
	GRIDSAMPLEGRASSSCENEGRAPH_API static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);
	GRIDSAMPLEGRASSSCENEGRAPH_API UGridSampleGrassPreset* GetPresetAsset() const;
	GRIDSAMPLEGRASSSCENEGRAPH_API void SetPresetAsset(UGridSampleGrassPreset* Preset);
	const FGridSampleGrassTuning& GetLocalTuning() const { return _Tuning.Get(); }
	/** The hand-drawn outlines. Each one with enough points grows its own patch while Shape is Custom Outline. */
	TConstArrayView<FGridSampleGrassEntityOutline> GetOutlines() const { return _Outlines.Get(); }
	GRIDSAMPLEGRASSSCENEGRAPH_API void SetOutlines(const TArray<FGridSampleGrassEntityOutline>& Outlines);
	/** One outline for each mesh piece, to start drawing from. A plain square when there is no mesh. */
	GRIDSAMPLEGRASSSCENEGRAPH_API TArray<FGridSampleGrassEntityOutline> MakeDefaultOutlines() const;
	/** How many patches this component grows, one for each mesh piece or usable custom outline. */
	GRIDSAMPLEGRASSSCENEGRAPH_API int32 NumPieces() const;
	/** The outline of one patch as straight pieces in the entity's own space. Piece zero is the component's own patch. */
	GRIDSAMPLEGRASSSCENEGRAPH_API void GetPieceOutline(int32 Piece, TArray<FVector2D>& OutPoints) const;
	GRIDSAMPLEGRASSSCENEGRAPH_API FTransform GetGrassTransform() const;
	GRIDSAMPLEGRASSSCENEGRAPH_API EGridSampleGrassMemberIssue BuildOutline(FGridSampleGrassMemberOutline& OutOutline, int32 Piece = 0) const;
	/** True when the grass follows the traced shape of its meshes. */
	bool UsesMeshFootprint() const { return !UsesCustomOutline() && !OwnerMeshPieces.IsEmpty(); }
	GRIDSAMPLEGRASSSCENEGRAPH_API bool GetUseOwnerBounds(Eaccessor);
	GRIDSAMPLEGRASSSCENEGRAPH_API void SetUseOwnerBounds(Eaccessor, bool Value);
	GRIDSAMPLEGRASSSCENEGRAPH_API Egrid_sample_grass_exclusion_shape GetShape(Eaccessor);
	GRIDSAMPLEGRASSSCENEGRAPH_API void SetShape(Eaccessor, Egrid_sample_grass_exclusion_shape Value);
	/** True when the authored outline was chosen as the shape, even while it has too few points to be used. */
	bool HasCustomOutlineShape() const { return _Shape.Get() == Egrid_sample_grass_exclusion_shape::CustomOutline; }
	/** True when the grass uses its authored outlines. With no outline of enough points the mesh footprint settings apply instead. */
	bool UsesCustomOutline() const { return HasCustomOutlineShape() && _Outlines.Get().ContainsByPredicate([](const FGridSampleGrassEntityOutline& Outline) { return Outline.Points.Num() >= GridSampleGrassExclusion::FSettings::MinOutlinePoints; }); }
	GRIDSAMPLEGRASSSCENEGRAPH_API UGridSampleGrassComponent* GetField() const;
	GRIDSAMPLEGRASSSCENEGRAPH_API TOptional<TNonNullPtr<grid_sample_grass_preset>> GetPreset(Eaccessor);
	GRIDSAMPLEGRASSSCENEGRAPH_API void SetPreset(Eaccessor, const TOptional<TNonNullPtr<grid_sample_grass_preset>>& Value);
	GRIDSAMPLEGRASSSCENEGRAPH_API void Enable();
	GRIDSAMPLEGRASSSCENEGRAPH_API void Disable();
	GRIDSAMPLEGRASSSCENEGRAPH_API TOptional<EVerseTrue> IsEnabled() const;
	GRIDSAMPLEGRASSSCENEGRAPH_API double GetHalfWidthCm(Eaccessor);
	GRIDSAMPLEGRASSSCENEGRAPH_API void SetHalfWidthCm(Eaccessor, double Value);
	GRIDSAMPLEGRASSSCENEGRAPH_API double GetHalfDepthCm(Eaccessor);
	GRIDSAMPLEGRASSSCENEGRAPH_API void SetHalfDepthCm(Eaccessor, double Value);
	GRIDSAMPLEGRASSSCENEGRAPH_API bool GetUseLandscapeHeight(Eaccessor);
	GRIDSAMPLEGRASSSCENEGRAPH_API void SetUseLandscapeHeight(Eaccessor, bool Value);
	GRIDSAMPLEGRASSSCENEGRAPH_API bool GetHideBelowField(Eaccessor);
	GRIDSAMPLEGRASSSCENEGRAPH_API void SetHideBelowField(Eaccessor, bool Value);
	GRIDSAMPLEGRASSSCENEGRAPH_API double GetHideBelowFieldOffsetCm(Eaccessor);
	GRIDSAMPLEGRASSSCENEGRAPH_API void SetHideBelowFieldOffsetCm(Eaccessor, double Value);

#if WITH_EDITOR
	bool HasPresetReference() const { return _Preset.Get().IsSet(); }
	GRIDSAMPLEGRASSSCENEGRAPH_API void SetLocalTuning(const FGridSampleGrassTuning& Tuning);
	GRIDSAMPLEGRASSSCENEGRAPH_API FText GetPlacementIssue() const;
	GRIDSAMPLEGRASSSCENEGRAPH_API FText GetShapeSource() const;
	bool UsesLandscapeHeight() const { return _UseLandscapeHeight.Get(); }
	bool IsHideBelowFieldEnabled() const { return _HideBelowField.Get(); }
	GRIDSAMPLEGRASSSCENEGRAPH_API virtual void SetHiddenInEditor(bool bHidden) override;
	GRIDSAMPLEGRASSSCENEGRAPH_API virtual void PostEditUndo() override;
	GRIDSAMPLEGRASSSCENEGRAPH_API virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override;
	GRIDSAMPLEGRASSSCENEGRAPH_API UGridSampleGrassOutlineComponent* GetOutlinePreview();
	GRIDSAMPLEGRASSSCENEGRAPH_API void EditOutlines(const TArray<FGridSampleGrassEntityOutline>& Outlines, EPropertyChangeType::Type ChangeType = EPropertyChangeType::ValueSet);
#endif

private:
	TPtr<TOptional<TNonNullPtr<grid_sample_grass_preset>>> _Preset;
	void OnRep__Preset();
	TPtr<FGridSampleGrassTuning> _Tuning;
	void OnTuningChanged();
	TPtr<TArray<FGridSampleGrassEntityOutline>> _Outlines;
	void OnRep__Outlines();
	/** The single outline of older content. MigrateOldShape moves it into _Outlines. */
	TPtr<FGridSampleGrassEntityOutline> _Outline;
	void OnRep__Outline();
	/** Turns the shape settings of older content into a custom outline, so saved grass keeps its place. */
	void MigrateOldShape();
	/** Kept so older content loads. Grass now takes its shape from its meshes or from custom outlines only. */
	TPtr<bool> _UseOwnerBounds;
	void OnRep__UseOwnerBounds();
	TObjectPtr<UGridSampleGrassPreset> LocalPreset;
	void UpdateMeshTracking();
	void OnOwnerMeshesChanged();
	/** Joins the world's grass field and follows the entity's meshes and transform. */
	void StartGrass();
#if WITH_EDITOR
	/** Starts the grass of components added to the scene while the process could not render. */
	static void HandleRenderingAvailable();
	static UE::RenderCore::FOnRenderingAvailableRegistration RenderingAvailableRegistration;
#endif // WITH_EDITOR
	TPtr<Egrid_sample_grass_exclusion_shape> _Shape;
	void OnRep__Shape();
	/** The separate pieces of the owner meshes seen from above, in the entity's own space, largest first. Empty when there is no visible mesh. */
	TArray<TArray<FVector2D>> OwnerMeshPieces;
	/** One for every patch after the first, registered with the field as a patch of its own. */
	TArray<TObjectPtr<UGridSampleGrassPieceSource>> ExtraPieces;
	/** Registers or removes patches until there is one for each further mesh piece or custom outline. */
	void SyncExtraPieces(bool bMarkDirty);
	void GatherExtraPiece(FGridSampleGrassMemberData& Data, int32 Piece);
	/** The settings every patch of this component shares. */
	void FillMemberSettings(FGridSampleGrassMemberData& Data);
	/** The meshes the outline was traced from, relative to the entity, so unchanged meshes are not traced again. */
	TArray<GridSampleGrassExclusion::FMeshInstance> TracedMeshes;
	/** Top of the traced meshes in the entity's own space. Only meaningful while TracedMeshes has entries. */
	double OwnerMeshTopCm = 0.0;
	/** True when the outline changed. */
	bool UpdateOwnerMeshOutline();
	GridSampleGrassSceneGraph::FMeshObserver MeshObserver;
	void SetEnabled(bool Value);
	TPtr<bool> _Enabled;
	void OnRep__Enabled();
	TPtr<double> _HalfWidthCm;
	void OnRep__HalfWidthCm();
	TPtr<double> _HalfDepthCm;
	void OnRep__HalfDepthCm();
	TPtr<bool> _UseLandscapeHeight;
	void OnRep__UseLandscapeHeight();
	TPtr<bool> _HideBelowField;
	void OnRep__HideBelowField();
	TPtr<double> _HideBelowFieldOffsetCm;
	void OnRep__HideBelowFieldOffsetCm();
	void GatherFieldMember(FGridSampleGrassMemberData& Data);
	void SetMemberIssue(EGridSampleGrassMemberIssue Issue) { MemberIssue = Issue; }
	EGridSampleGrassMemberIssue MemberIssue = EGridSampleGrassMemberIssue::None;
	void UpdateTransform(float DeltaSeconds);
	void StopGrass();
	TWeakObjectPtr<transform_component> TransformComponent;
	TWeakObjectPtr<UGridSampleGrassFieldSubsystem> FieldSubsystem;
	TWeakObjectPtr<grid_sample_grass_preset> BoundPreset;
	FUpdateConnector TransformConnector;
#if WITH_EDITOR
	void OnObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& Event);
	FDelegateHandle PropertyChangedHandle;
	bool bHiddenInEditor = false;
	TObjectPtr<UGridSampleGrassOutlineComponent> OutlinePreview;
#endif
};
}
