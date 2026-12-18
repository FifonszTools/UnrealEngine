// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Math/BoxSphereBounds.h"
#include "Math/Color.h"
#include "Math/Transform.h"
#include "MeshDrawCommandStatsDefines.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/NotNull.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"

#define UE_API COMPONENT_API

namespace verse
{
class entity;
class material;
class mesh_component;
}

class UBodySetup;
class UMaterialInterface;
class FProperty;
class FReferenceCollector;
struct FCustomPrimitiveData;

/**
 * Declares the type id of an implementation that callers reach through mesh_component::GetImplementationAs<T>().
 * Only the types used as a cast target need it, and GetImplementationAs<T>() does not compile for a T without it.
 * A subclass without it matches its closest declared base.
 */
#define UE_MESH_ENTITY_COMPONENT_IMPL_TYPE(TYPE, BASE) \
	using FTypeIdOwner = TYPE; \
	static const FName& GetTypeId() { static const FName TypeId(#TYPE); return TypeId; } \
	virtual bool IsOfType(FName InTypeId) const override { return InTypeId == GetTypeId() || BASE::IsOfType(InTypeId); }

// Base implementation for a mesh_component
struct FMeshEntityComponentBaseImpl
{
	UE_API explicit FMeshEntityComponentBaseImpl(verse::mesh_component& InOwner);
	UE_API virtual ~FMeshEntityComponentBaseImpl();

	/** The type that declared GetTypeId(). A subclass that does not redeclare it inherits its base's, so GetImplementationAs<T>() requires it to be T. */
	using FTypeIdOwner = FMeshEntityComponentBaseImpl;

	/** Type id matched by mesh_component::GetImplementationAs<T>(). The implementations used as a cast target redeclare it with UE_MESH_ENTITY_COMPONENT_IMPL_TYPE. */
	static const FName& GetTypeId() { static const FName TypeId("FMeshEntityComponentBaseImpl"); return TypeId; }

	/** True when this implementation is, or derives from, the implementation type with the given id. */
	virtual bool IsOfType(FName InTypeId) const { return InTypeId == GetTypeId(); }

	virtual void OnConstructInternal() {}
	virtual void InitializeMass(TNotNull<verse::entity*> Entity) {}
	virtual void OnInitialized() {}
	virtual void OnUninitializing() {}
	virtual void AddToWorld() PURE_VIRTUAL(FMeshEntityComponentBaseImpl::AddToWorld, );
	virtual void RemoveFromWorld() PURE_VIRTUAL(FMeshEntityComponentBaseImpl::RemoveFromWorld, );
	virtual void BeginSimulation() PURE_VIRTUAL(FMeshEntityComponentBaseImpl::BeginSimulation, );
	virtual void EndSimulation() PURE_VIRTUAL(FMeshEntityComponentBaseImpl::EndSimulation, );
	virtual UBodySetup* GetBodySetup() const PURE_VIRTUAL(FMeshEntityComponentBaseImpl::GetBodySetup, return nullptr; );
	virtual void SetParameterFromProperty(const FProperty* InProperty) PURE_VIRTUAL(FMeshEntityComponentBaseImpl::SetParameterFromProperty, );
	virtual void OnVisualPropertyChanged() PURE_VIRTUAL(FMeshEntityComponentBaseImpl::OnVisualPropertyChanged, );
	virtual bool IsAddedToWorld() const PURE_VIRTUAL(FMeshEntityComponentBaseImpl::IsAddedToWorld, return false; );
	virtual const FBoxSphereBounds& GetBounds() const PURE_VIRTUAL(FMeshEntityComponentBaseImpl::GetBounds, static FBoxSphereBounds DefaultBounds; return DefaultBounds; );
	virtual FBoxSphereBounds GetLocalBounds() const PURE_VIRTUAL(FMeshEntityComponentBaseImpl::GetLocalBounds, return FBoxSphereBounds(); );
	virtual void PrecachePSOs() PURE_VIRTUAL(FMeshEntityComponentBaseImpl::PrecachePSOs, );
	virtual int32 GetNumMaterials() const PURE_VIRTUAL(FMeshEntityComponentBaseImpl::GetNumMaterials, return 0; );
	virtual int32 GetMaterialSlotIndex(FName InMaterialSlotName) const PURE_VIRTUAL(FMeshEntityComponentBaseImpl::GetMaterialSlotIndex, return INDEX_NONE; );

#if WITH_EDITOR
	virtual	 void SetOverlayColor(FColor InOverlayColor) {}
	virtual  void SetRenderAsSelected(bool bSelected) PURE_VIRTUAL(FMeshEntityComponentBaseImpl::SetRenderAsSelected, );
	virtual  void SetLevelInstanceEditingState(bool bInLevelInstanceEditingState) PURE_VIRTUAL(FMeshEntityComponentBaseImpl::SetLevelInstanceEditingState, );
	virtual  void SetHiddenInEditor(bool bHidden) PURE_VIRTUAL(FMeshEntityComponentBaseImpl::SetHiddenInEditor, );
	virtual  bool IsHiddenInEditor() const PURE_VIRTUAL(FMeshEntityComponentBaseImpl::IsHiddenInEditor, return false; );

	/**
	 * Called after the owning component's mesh asset wrapper is redirected (consolidation, package reload, or force delete;
	 * Verse.Assets.ClearAssetOnObjectForceDelete gates clearing the path on force delete and dropped-asset reload).
	 * Implementations that cache the resolved UObject in Mass fragments update or strip them here.
	 */
	virtual void OnMeshAssetRedirected() {}
#endif // WITH_EDITOR

	virtual void AddReferencedObjects(FReferenceCollector& Collector) {}
	virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) {}

	/** Deliver the owning component's custom primitive data to the presentation; implementations may defer the visual update. Called after the per-player callback pass. */
	virtual void FlushCustomPrimitiveDataToScene()
	{
	}

	/**
	 * The owning component's render-only override changed (see mesh_component::GetRenderTransform).
	 * The presentation must redraw at it while the simulated transform, physics and gameplay bounds stay untouched.
	 */
	virtual void OnRenderTransformOverrideChanged()
	{
	}

	virtual void OnOwnerBeginDestroy() {}
	virtual bool IsReadyForOwnerFinishDestroy() const { return true; }
	virtual void OnOwnerFinishDestroy() {}

	/** Called when r.DetailMode or the owning component's detail mode may have changed and the implementation stays in the world. */
	virtual void OnDetailModeChanged() {}

#if MESH_DRAW_COMMAND_STATS
	// No-op for the impls that do not render.
	virtual void SetMeshDrawCommandStatsCategory(FName InCategory) {}
#endif // MESH_DRAW_COMMAND_STATS

	UE_API verse::mesh_component* GetMeshComponent() const;
	UE_API TNotNull<verse::mesh_component*> GetMeshComponentChecked() const;

	/** The slot-aligned runtime materials. */
	UE_API void GetMaterialsFromComponent(TArray<TObjectPtr<verse::material>>& OutMaterials) const;

	/** The slot materials as UMaterialInterface (the internal MID when one exists), for sinks
	    that cannot hold a runtime material (reflected Mass fragments, engine component setters). */
	UE_API void GetMaterialsFromComponent(TArray<TObjectPtr<UMaterialInterface>>& OutMaterials) const;

	/** Return the transform of a named socket or bone. Return true if found, false otherwise. */
	virtual bool GetSocketTransform(FName InSocketName, FTransform& OutTransform, bool bWorldSpace) const { return false; }

	/** Existence-only check for a socket or bone. */
	virtual bool HasSocket(FName InSocketName) const { return false; }

	/** Return true if the socket's value is fixed/does not change over time. */
	virtual bool AreSocketTransformsFixed() const { return true; }

	/** Hide/show of a material section. */
	virtual void SetMaterialSlotHidden(FName InMaterialSlotName, bool bHidden) {}

protected:
#if WITH_EDITOR
	/**
	 * Call after this implementation reordered its material slots while staying attached, so the owner's slot-aligned
	 * material cache follows each slot by name. OldMaterialSlotNames lists the slot names in their previous order.
	 */
	UE_API void RemapOwnerMaterialCache(TConstArrayView<FName> OldMaterialSlotNames);
#endif // WITH_EDITOR

	// The owning verse mesh_component. Stays valid for the whole lifetime of an impl the component owns through its
	// TUniquePtr, since the component outlives it. An impl owned by another impl instead can outlive the component (a
	// retired packed mesh batch render state does), so it has to make sure the component is still alive before going
	// through Owner.
	verse::mesh_component* Owner = nullptr;
};

#undef UE_API
