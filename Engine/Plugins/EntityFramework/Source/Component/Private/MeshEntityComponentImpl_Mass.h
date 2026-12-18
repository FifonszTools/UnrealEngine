// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MeshEntityComponentBaseImpl.h"
#include "SceneTypes.h"

class UBodySetup;
class UMaterialInterface;
struct FMassOverrideMaterialsFragment;
struct FMassVisualizationMeshFragment;
struct FMassEditorVisualizationFragment;

// Mass implementation for a mesh_component
struct FMeshEntityComponentImpl_Mass : public FMeshEntityComponentBaseImpl
{
	using FMeshEntityComponentBaseImpl::FMeshEntityComponentBaseImpl;

	virtual void AddToWorld() override;
	virtual void RemoveFromWorld() override;
	virtual void BeginSimulation() override;
	virtual void EndSimulation() override;
	virtual UBodySetup* GetBodySetup() const override;
	virtual void SetParameterFromProperty(const FProperty* InProperty) override;
	virtual void OnVisualPropertyChanged() override;
	virtual bool IsAddedToWorld() const override;
	virtual const FBoxSphereBounds& GetBounds() const override;
	virtual FBoxSphereBounds GetLocalBounds() const override;
	virtual void PrecachePSOs() override;
	virtual int32 GetNumMaterials() const override;
	virtual int32 GetMaterialSlotIndex(FName InMaterialSlotName) const override;
	virtual bool GetSocketTransform(FName InSocketName, FTransform& OutTransform, bool bWorldSpace) const override;
	virtual bool HasSocket(FName InSocketName) const override;
	virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) override;
	virtual void FlushCustomPrimitiveDataToScene() override;
	virtual void OnRenderTransformOverrideChanged() override;
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
#if MESH_DRAW_COMMAND_STATS
	/** Republishes the visualization fragment with the category, which rebuilds the proxy with it. */
	virtual void SetMeshDrawCommandStatsCategory(FName InCategory) override;
#endif // MESH_DRAW_COMMAND_STATS

	/**
	 * Nulls every entry of a slot-aligned material snapshot that still holds the default surface material, so the
	 * slot falls through to the mesh asset's material in the render-state helpers instead of becoming an override.
	 * Verse mesh reflection defaults unauthored slot fields to UMaterial::GetDefaultMaterial(MD_Surface), so an
	 * entry equal to it was never explicitly assigned. The legacy impl never promotes untouched fields to
	 * overrides, and the Mass snapshot must match. An explicit assignment of the default surface material itself
	 * is indistinguishable from an untouched field and also falls through.
	 * Returns true when any explicitly assigned entry remains.
	 */
	static bool NullOutUnassignedDefaultMaterials(TArray<TObjectPtr<UMaterialInterface>>& InOutOverrideMaterials);

	/** Fills the visualization fragment from the component's authored mesh flags. */
	static void BuildVisualizationMeshFragment(TNotNull<const verse::mesh_component*> Component, FMassVisualizationMeshFragment& OutFragment);

	/**
	 * Replaces the override materials fragment's slots with the component's slot-aligned materials, with unassigned defaults nulled out
	 * (see NullOutUnassignedDefaultMaterials). Returns true when any slot is an explicit override, i.e. the fragment is worth staging.
	 */
	static bool BuildOverrideMaterialsFragment(TNotNull<const verse::mesh_component*> Component, FMassOverrideMaterialsFragment& OutFragment);

#if WITH_EDITOR
	virtual  void SetOverlayColor(FColor InOverlayColor) override;
	virtual  void SetRenderAsSelected(bool bSelected) override;
	virtual  void SetLevelInstanceEditingState(bool bInLevelInstanceEditingState) override;
	virtual  void SetHiddenInEditor(bool bHidden) override;
	virtual  bool IsHiddenInEditor() const override;
	virtual void OnMeshAssetRedirected() override;
#endif // WITH_EDITOR

private:
	/**
	 * Publishes the visualization and override-materials fragments built from the component.
	 * SignalOnChange is raised for each of the two that changed, where its write runs.
	 * A write made while Mass is processing runs at the command flush.
	 * The removal of the override materials is the exception, read off the live entity at the call.
	 * It is always raised before the Mass entity is built.
	 * UE::SceneGraphAPI::Mass::NoSignalOnChange raises nothing.
	 */
	void SetupVisualizationMeshFragment(TNotNull<verse::entity*> Entity, TNotNull<verse::mesh_component*> Component, FName SignalOnChange);

	/** Whether a MeshDrawCommandStats category is set, which an ISM group cannot report per entity. */
	bool HasMeshDrawCommandStatsCategory() const;

	/**
	 * Publishes the component's render transform override as FMassMeshRenderTransformOverrideFragment, and takes it back once it is cleared.
	 * Without an override the mesh is rendered at the entity's render pose, which the SceneGraph transform publication keeps.
	 */
	void PublishRenderTransformOverride();

	/** Graphics bounds of the static mesh asset transformed into the given space; a zero bound at the transform location when the asset is not a static mesh. */
	FBoxSphereBounds ComputeBounds(const FTransform& LocalToWorld) const;

	/**
	 * Backing storage for the GetBounds const-ref contract.
	 * Refreshed on every GetBounds call: transforms flow through Mass, so nothing here hears a move.
	 */
	mutable FBoxSphereBounds CachedWorldBounds;

	/**
	 * The override materials last staged in FMassOverrideMaterialsFragment, which references them weakly. Held here like
	 * FMeshEntityComponentImpl::OverrideMaterials, so a material stays alive while the entity renders with it even after its
	 * verse::material resolves to something else. Deliberately kept when the fragment is removed (mesh hidden, RemoveFromWorld):
	 * the render state that used the materials is torn down later, through Mass. Replaced on the next change, released with the impl.
	 */
	TArray<TObjectPtr<UMaterialInterface>> OverrideMaterials;

	/**
	 * The generation OverrideMaterials replaced on the last change. The render state built from it is rebuilt later, through Mass,
	 * so its materials must outlive the swap; released on the following change.
	 */
	TArray<TObjectPtr<UMaterialInterface>> PreviousOverrideMaterials;

	// One warning per component for custom primitive data written to an ISM-batched entity (see FlushCustomPrimitiveDataToScene).
	bool bWarnedCustomPrimitiveDataOnISM = false;

	// A disabled mesh stays in the scene but leaves the world, so scene membership cannot stand in for this flag.
	bool bAddedToWorld = false;

	// Whether the entity carries the override fragment this mesh published.
	bool bRenderTransformOverridePublished = false;

	// Whether the entity carries the custom primitive data fragment this mesh published.
	bool bCustomPrimitiveDataPublished = false;

#if MESH_DRAW_COMMAND_STATS
	/** The category set through SetMeshDrawCommandStatsCategory, staged in every visualization fragment this impl publishes. */
	FName MeshDrawCommandStatsCategory;
#endif // MESH_DRAW_COMMAND_STATS

#if WITH_EDITOR
	bool bRenderAsSelected = false;
	bool bHiddenInEditor = false;
	bool bLevelInstanceEditingState = false;
	FColor OverlayColor = FColor(ForceInitToZero);

	/** The editor visualization state as the members above describe it, ready to publish. */
	FMassEditorVisualizationFragment BuildEditorVisualizationFragment() const;
	void SetupEditorVisualizationMeshFragment(TNotNull<verse::entity*> Entity) const;
	void UpdateEditorVisualizationMeshFragment(FName SignalName) const;
#endif// WITH_EDITOR
};

