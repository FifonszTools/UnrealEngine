// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Component.h"
#include "Components/ComponentInterfaces.h"
#include "Containers/ArrayView.h"
#include "Containers/StaticArray.h"
#include "Bounded.h"
#include "Engine/EngineTypes.h"
#include "Mass/ArchetypeCompositionTypes.h"
#include "MeshDrawCommandStatsDefines.h"
#include "RenderCommandFence.h"
#include "Collision/CollisionQuery.h"
#include "SceneTypes.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "UpdateConnector.h"
#include "VerseAssetsDefines.h"
#include "VerseCollisionEventDispatcher.h"
#include "VersePredictsTypes.h"
#include "VersePredictsUtils.h"
#include "PhysicsEngine/PhysicsBodyInstanceOwnerInterface.h"

#include "SceneGraph.detail_mode.gen.h"
#include "SceneGraph.mesh_component.gen.h"

#define UE_API COMPONENT_API

class IInterface_AsyncCompilation;
class FPrimitiveSceneProxy;
class FStaticMeshEntityComponentInterface;
class HHitProxy;
class UMeshComponent;
class UBodySetup;
class UMaterialInterface;
class UStaticMesh;
struct FMeshEntityComponentBaseImpl;
struct FMeshEntityComponentPhysicsImpl;
class rigid_body;
struct FStaticMeshSceneProxyDesc;

namespace Chaos
{
	struct FCollisionEventData;
} // namespace Chaos

namespace Nanite
{
	struct FMaterialAudit;
} // namespace Nanite

namespace Scalability
{
	struct FQualityLevels;
} // namespace Scalability

namespace verse {

	class listenable;
	class mesh;
	class material;
	class transform_component;
	struct overlap_hit;
	class FVerseRigidBody;
	class subscribable_event_intrnl;
	class mesh_part;
	class has_ue_physics_properties_impl;

	class mesh_component : public component, public IPhysicsBodyInstanceOwnerResolver
	{
		MESH_COMPONENT_DEF();

	public:

		TVal<TNonNullPtr<verse::mesh>> Mesh{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };

		UE_API mesh_component();
		// Declared out-of-line (defined in the .cpp) so the TUniquePtr<FMeshEntityComponentBaseImpl> Impl
		// member is destroyed where the impl type is complete, not at every include site.
		UE_API virtual ~mesh_component();

		UE_API virtual void OnBeginSimulation() override;
		UE_API virtual void OnEndSimulation() override;
	
		// Needed to support UINTERFACE casting, should get moved to code generation
		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		virtual UObject* _getUObject() const override { return const_cast<mesh_component*>(this); }
		PRAGMA_ENABLE_DEPRECATION_WARNINGS

		// component interface
		UE_API virtual void OnInitializedInternal() override;
		UE_API virtual void OnUninitializingInternal() override;
#if WITH_EDITOR
		UE_API virtual void OnTearDownForReInstantiation(TNotNull<UWorld*> InWorld) override;
#endif
		UE_API virtual void OnAddedToSceneInternal() override;
		UE_API virtual void OnRemovingFromSceneInternal() override;
		UE_API virtual void OnBeginSimulationInternal() override;
		UE_API virtual void OnEndSimulationInternal() override;
		UE_API virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) override;
		UE_API virtual void GetLifetimeReplicatedProps(TArray<class FLifetimeProperty>& OutLifetimeProps) const override;
		UE_API virtual void OnPredictsClientSetObjectID() override;

		//~Begin IPhysicsBodyInstanceOwnerResolver
		UE_API virtual IPhysicsBodyInstanceOwner* ResolvePhysicsBodyInstanceOwner(Chaos::FConstPhysicsObjectHandle PhysicsObject) override;
		//~End IPhysicsBodyInstanceOwnerResolver

		/** Gets the underlying rigid body */
		UE_API TNonNullPtr<rigid_body> GetRigidBody();

		/** Gets an asset pointer from the Mesh assets, could be null, static mesh or skinned asset */
		UE_API virtual UObject* GetUEAsset() const;

#if WITH_EDITORONLY_DATA
		/**
		 * Whether the component renders the asset its Mesh field references. False for a class that generates its own mesh and ignores that
		 * field (capsule_mesh_component). Depends only on the class, so it can be asked of the class default object, without initializing a
		 * component or loading a mesh.
		 */
		virtual bool DrawsMeshAsset() const
		{
			return true;
		}
#endif // WITH_EDITORONLY_DATA

		/** Verse material setters and getters */
		UE_API void SetMaterial(const TObjectPtr<verse::material>& InMaterial, int32 Index);
		UE_API verse::material* GetMaterial(int32 Index = 0) const;
		UE_API TArray<TNonNullPtr<verse::material>> GetMaterials() const;

		// Number of UE-side material slots (size of the slot-aligned cache, equal to Impl->GetNumMaterials()).  NOT the Verse-visible material count.
		inline int32 GetUENumMaterials() const
		{
			return Materials.Num();
		}

		/** Getters for the UE material pointers from within the Verse material assets*/
		UE_API UMaterialInterface* GetUEMaterial(int32 Index = 0) const;
		UE_API void GetUEMaterials(TArray<TObjectPtr<UMaterialInterface>>& OutMaterials) const;

		/** The slot-aligned materials. An entry is null only when the slot has no generated Verse field
		    (the class doesn't model it) and no SetMaterial call targeted it; such a slot renders the mesh's
		    own material. Modeled slots are never null: Verse initializes their fields with class defaults. */
		const TArray<TObjectPtr<verse::material>>& GetSlotMaterials() const
		{
			return Materials;
		}

#if WITH_EDITOR
		/**
		Internal only setter used to force a Verse mesh component's materials array to match a UE mesh component's array
		Note: Does not set the appropriate Verse generated class for the material, so you can not modify the parameterization!
		*/
		UE_API void SetMaterialsFromUEMeshComponent(const UMeshComponent* InMeshComponent);
#endif //WITH_EDITOR

		/** Gets the UBodySetup from the mesh asset*/
		UE_API virtual UBodySetup* GetBodySetup();

		/**
		 * The PhysicsTransformUpdate graph node: pushes the finalized entity transform onto the physics body.
		 * Registered in the world's stand-alone PhysicsTransformUpdate graph so physics queries can run it on demand.
		 */
		UE_API void UpdatePhysicsTransform(float DeltaTime);

		/** Writes the entity transform onto the physics body. The graph node above and the push a query runs while that node awaits placement both end here. */
		void PushPhysicsTransform();

		UE_API void Enable();
		UE_API void Disable();
		UE_API TOptional<EVerseTrue> IsEnabled();
		UE_API TOptional<EVerseTrue> IsEnabledPredicts();

		inline bool IsCollidable() const
		{
			return CollidableInternal.Get();
		}

		UE_API void SetCollidable(Eaccessor, bool bInCollidable);

		inline bool IsQueryable(Eaccessor) const
		{
			return QueryableInternal.Get();
		}

		UE_API void SetQueryable(Eaccessor, bool bInQueryable);

		inline bool IsVisible() const
		{
			return VisibleInternal.Get();
		}

		UE_API void SetIsVisible(Eaccessor, bool bInVisible);

		// Verse setter for Visible; unlike SetIsVisible, it does not call OnVisualPropertyChanged.
		UE_API void SetVisible(Eaccessor, bool bInVisible);

		// Verse SetVisiblePredicts: a client shows it at once; the counter settles it.
		UE_API void SetVisiblePredicts(const bool bInVisible);

		inline bool CanAffectNavigation() const
		{
			return CanAffectNavigationInternal.Get();
		}

		UE_API void SetCanAffectNavigation(Eaccessor, bool bInCanAffectNavigation);

		UE_API FTransform GetTransform() const;

		UE_API void GetBoundedGlobalBox(FBoundedBox& OutBoundedBox) const;
		UE_API void GetBoundedGlobalBoxPredicts(FBoundedBox& OutBoundedBox) const;
		UE_API void GetBoundedLocalBox(FBoundedBox& OutBoundedBox) const;
		UE_API void GetBoundedLocalBoxPredicts(FBoundedBox& OutBoundedBox) const;
		
		UE_API TArray<TNonNullPtr<verse::mesh_part>> GetMeshParts() const;
		UE_API TArray<TNonNullPtr<verse::mesh_part>> GetMeshPartsPredicts() const;

		enum class EVisitResult : uint8
		{
			Continue,
			Stop,
		};

		// Iterates over each mesh part. The lambda returns EVisitResult::Continue to keep iterating, or EVisitResult::Stop to break out early.
		// Prefer this to GetMeshParts when the parts are only being visited: it builds no array, and the
		// visitor is only ever called during the visit, so TFunctionRef keeps the lambda off the heap.
		UE_API void ForEachMeshPart(TFunctionRef<EVisitResult(verse::mesh_part&, const FProperty&)> Lambda);

#if WITH_EDITOR

	public:
		UE_API virtual void SetRenderAsSelected(bool bSelected) override;
		UE_API virtual void SetHiddenInEditor(bool bHidden) override;
		UE_API virtual void SetLevelInstanceEditingState(bool bLevelInstanceEditingState);

#endif // WITH_EDITOR

		UE_API static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

		//~Begin UObject interface
		UE_API virtual void BeginDestroy() override;
		UE_API virtual bool IsReadyForFinishDestroy() override;
		UE_API virtual void FinishDestroy() override;
		//~End UObject interface

		UE_API void SetWantsImplementation(bool bWants);

		/** Given a slot's wrapper, the class a replacement should be instantiated with, or null to keep it. Bound by one owner at a time: pass an unbound delegate to clear. */
		using FMaterialSlotClassResolver = TDelegate<UClass*(TNotNull<material*>)>;
		UE_API static void SetMaterialSlotClassResolver(FMaterialSlotClassResolver InResolver);

		DECLARE_MULTICAST_DELEGATE_OneParam(FMeshEntityComponentEvent, mesh_component&)
		FMeshEntityComponentEvent& GetOnMaterialChangedDelegate() const
		{
			return OnMaterialsChangedEvent;
		}
		FMeshEntityComponentEvent& GetOnEnabledChangedDelegate() const
		{
			return OnEnabledChangedEvent;
		}

		UE_API FVerseRigidBody* GetVerseRigidBody();
		UE_API const FVerseRigidBody* GetVerseRigidBody() const;

		/** Whether this mesh's body should exist but has not been created yet, for example when Mass delays it. It appears later without any other change. */
		UE_API bool IsBodyPending() const;

		/**
		 * The mesh changed connector. It is registered on the first call, and unregistered when the mesh is uninitialized or destroyed.
		 * Signaled when enabled, Collidable, Queryable, a part's collision profile name, the local bounds or world presence change, or when the mesh is removed from an entity that stays in the scene.
		 * Not signaled for moves, render-only changes or other rigid body settings.
		 */
		UE_API const FUpdateConnector& GetMeshChangedConnector() const;

		/////////////////////////////////////////////////////////////////////////////////
		// Physics Replication Hook
		UE_API void UpdateIsDynamic(bool IsDynamic);
		/////////////////////////////////////////////////////////////////////////////////

		/////////////////////////////////////////////////////////////////////////////////
		// FN1 Internal Extensions BEGIN

		// Mirrored by FEntityMetaDataMeshComponentValues (MeshComponentMetaData.h): logic added to one of these getters must be added there too.
		int64 GetTranslucencySortPriority() const { return TranslucencySortPriority.Get(); }
		bool GetAffectDynamicIndirectLighting() const { return AffectDynamicIndirectLighting.Get(); }
		bool GetAffectIndirectLightingWhileHidden() const { return AffectIndirectLightingWhileHidden.Get(); }
		bool GetCastShadow() const { return CastShadow.Get(); }
		bool GetCastShadowAsTwoSided() const { return CastShadowAsTwoSided.Get(); }
		bool GetCastHiddenShadow() const { return CastHiddenShadow.Get(); }
		bool GetCastFarShadow() const { return CastFarShadow.Get(); }
		bool GetCastInsetShadow() const { return CastInsetShadow.Get(); }
		bool GetCastContactShadow() const { return CastContactShadow.Get(); }
		bool GetHiddenInGame() const { return HiddenInGame.Get(); }
		bool GetNeverDistanceCull() const { return NeverDistanceCull.Get(); }
		UE_API float GetMaxDrawDistance() const;
		bool GetReceivesDecals() const { return ReceivesDecals.Get(); }
		bool GetRenderCustomDepth() const { return RenderCustomDepth.Get(); }
		int64 GetCustomDepthStencilValue() const { return CustomDepthStencilValue.Get(); }
		bool GetAffectedByLightingChannel0() const { return AffectedByLightingChannel0.Get(); }
		bool GetAffectedByLightingChannel1() const { return AffectedByLightingChannel1.Get(); }
		bool GetAffectedByLightingChannel2() const { return AffectedByLightingChannel2.Get(); }
		UE_API FLightingChannels GetLightingChannels() const;
		bool GetVisibleInReflections() const { return VisibleInReflections.Get(); }
		bool GetVisibleInRayTracing() const { return VisibleInRayTracing.Get(); }
		bool GetEvaluateWorldPositionOffset() const { return EvaluateWorldPositionOffset.Get(); }
		UE_API int32 GetWorldPositionOffsetDisableDistance() const;
		UE_API int64 GetWorldPositionOffsetDisableDistanceInternal(Eaccessor) const;
		Edetail_mode GetDetailMode() const { return DetailMode.Get(); }
		/** The saved Enabled (Enable, Disable): whether the mesh may be added to the world (UE::SceneGraph::MeshVisualization::ShouldAddToWorld). */
		bool GetEnabled() const { return Enabled.Get(); }

		UE_API void SetTranslucencySortPriority(int64 InTranslucencySortPriority);
		UE_API void SetAffectDynamicIndirectLighting(bool InAffectDynamicIndirectLighting);
		UE_API void SetAffectIndirectLightingWhileHidden(bool InAffectIndirectLightingWhileHidden);
		UE_API void SetCastShadow(bool InCastShadow);
		UE_API void SetCastShadowAsTwoSided(bool InCastShadowAsTwoSided);
		UE_API void SetCastHiddenShadow(bool InCastHiddenShadow);
		UE_API void SetCastFarShadow(bool InCastFarShadow);
		UE_API void SetCastInsetShadow(bool InCastInsetShadow);
		UE_API void SetCastContactShadow(bool InCastContactShadow);
		UE_API void SetHiddenInGame(bool InHiddenInGame);
		UE_API void SetNeverDistanceCull(bool InNeverDistanceCull);
		UE_API void SetMaxDrawDistance(double InMaxDrawDistance);
		UE_API void SetReceivesDecals(bool InReceivesDecals);
		UE_API void SetRenderCustomDepth(bool InRenderCustomDepth);
		UE_API void SetCustomDepthStencilValue(int64 InCustomDepthStencilValue);
		UE_API void SetAffectedByLightingChannel0(bool InAffectedByLightingChannel0);
		UE_API void SetAffectedByLightingChannel1(bool InAffectedByLightingChannel1);
		UE_API void SetAffectedByLightingChannel2(bool InAffectedByLightingChannel2);
		UE_API void SetVisibleInReflections(bool InVisibleInReflections);
		UE_API void SetVisibleInRayTracing(bool InVisibleInRayTracing);
		UE_API void SetEvaluateWorldPositionOffset(bool InEvaluateWorldPositionOffset);
		UE_API void SetWorldPositionOffsetDisableDistance(int64 InWorldPositionOffsetDisableDistance);
		UE_API void SetWorldPositionOffsetDisableDistanceInternal(Eaccessor, int64 InWorldPositionOffsetDisableDistance);
		UE_API void SetDetailMode(Edetail_mode InDetailMode);

		// Custom primitive data, the Verse port of UPrimitiveComponent's. The saved defaults (CustomPrimitiveDataDefaultsInternal) seed the
		// runtime store (CustomPrimitiveData) at initialization, and any change to them resets it. Writes follow UPrimitiveComponent's
		// SetPrimitiveData rules: a start index outside [0, NumCustomPrimitiveDataFloats) or no values writes nothing, a gap before the
		// start index is zero filled, and values past the last index are dropped. Defaults and runtime writes made through this API
		// replicate; writes through GetCustomPrimitiveDataForWrite do not.
		TArray<double> GetCustomPrimitiveDataDefaults() const { return CustomPrimitiveDataDefaultsInternal.Get(); }
		UE_API void SetCustomPrimitiveDataDefaults(TConstArrayView<double> InDefaults);
		UE_API void SetCustomPrimitiveDataDefaultsInternal(Eaccessor, const TArray<double>& InDefaults);
		UE_API void SetDefaultCustomPrimitiveData(int64 DataIndex, const TArray<double>& Values);
		UE_API void SetCustomPrimitiveData(int64 DataIndex, const TArray<double>& Values);
		UE_API TOptional<int64> GetCustomPrimitiveDataIndexForScalarParameter(const verse::string& ParameterName) const;
		UE_API TOptional<int64> GetCustomPrimitiveDataIndexForVectorParameter(const verse::string& ParameterName) const;
		UE_API void SetScalarParameterForCustomPrimitiveData(const verse::string& ParameterName, double Value);
		UE_API void SetVectorParameterForCustomPrimitiveData(const verse::string& ParameterName, const TArray<double>& Values);

		// FN1 Internal Extensions END
		/////////////////////////////////////////////////////////////////////////////////

		using FImplementationFactory = TFunction<TUniquePtr<FMeshEntityComponentBaseImpl>(verse::mesh_component&)>;

		// Register a default implementation factory, used when no implementation has been specified
		UE_API static void RegisterDefaultImplementation(FName InAssetClassName, FImplementationFactory InFactory);

		// Unregister a default implementation factory, previously registered via RegisterDefaultImplementation
		UE_API static void UnregisterDefaultImplementation(FName InAssetClassName);

		using FPhysicsImplementationFactory = TFunction<TUniquePtr<FMeshEntityComponentPhysicsImpl>(verse::mesh_component&)>;

		// Register the physics implementation factory of an asset type whose physics is not the component's rigid body
		UE_API static void RegisterDefaultPhysicsImplementation(FName InAssetClassName, FPhysicsImplementationFactory InFactory);

		// Unregister a physics implementation factory, previously registered via RegisterDefaultPhysicsImplementation
		UE_API static void UnregisterDefaultPhysicsImplementation(FName InAssetClassName);

#if WITH_EDITOR
		using FEditorDestroyHandler = TFunction<void(verse::mesh_component&, UObject&)>;

		// Register a handler notified when a mesh_component referencing an asset of InAssetClassName is destroyed in the editor
		UE_API static void RegisterEditorDestroyHandler(FName InAssetClassName, FEditorDestroyHandler InHandler);

		// Unregister an editor destroy handler previously registered via RegisterEditorDestroyHandler
		UE_API static void UnregisterEditorDestroyHandler(FName InAssetClassName);

		UE_API virtual void OnEditorDestroy() override;
#endif // WITH_EDITOR

		// Return the implementation when it is, or derives from, a T declared with UE_MESH_ENTITY_COMPONENT_IMPL_TYPE, nullptr otherwise
		template<typename T>
		T* GetImplementationAs()
		{
			static_assert(std::is_same_v<typename T::FTypeIdOwner, T>, "GetImplementationAs<T>: T must declare UE_MESH_ENTITY_COMPONENT_IMPL_TYPE, otherwise it matches every implementation of its base");
			return static_cast<T*>(GetImplementationOfType(T::GetTypeId()));
		}

		template<typename T>
		const T* GetImplementationAs() const
		{
			static_assert(std::is_same_v<typename T::FTypeIdOwner, T>, "GetImplementationAs<T>: T must declare UE_MESH_ENTITY_COMPONENT_IMPL_TYPE, otherwise it matches every implementation of its base");
			return static_cast<const T*>(GetImplementationOfType(T::GetTypeId()));
		}

		// Return the implementation when it is, or derives from, the implementation type with the given id, nullptr otherwise
		UE_API FMeshEntityComponentBaseImpl* GetImplementationOfType(FName InTypeId);
		UE_API const FMeshEntityComponentBaseImpl* GetImplementationOfType(FName InTypeId) const;

#if MESH_DRAW_COMMAND_STATS
		UE_API void SetMeshDrawCommandStatsCategory(FName InCategory);
#else
		void SetMeshDrawCommandStatsCategory(FName) {}
#endif // MESH_DRAW_COMMAND_STATS

		// Per-player Custom Primitive Data support. Sibling components (e.g. player_primitive_data_component) write the
		// mesh's CPD through these: GetCustomPrimitiveDataForWrite() returns the live buffer to write into, and
		// FlushCustomPrimitiveDataToScene() delivers it to the presentation after the per-player callback pass.
		// The store lives on the component so siblings can stage data at any point after attach, independent of the render impl's lifetime.
		UE_API FCustomPrimitiveData* GetCustomPrimitiveDataForWrite();
		UE_API void FlushCustomPrimitiveDataToScene();
		const FCustomPrimitiveData& GetCustomPrimitiveData() const
		{
			return CustomPrimitiveData;
		}

		// Render-only world transform the mesh is drawn with, for client-side smoothing and presentation.
		// GetTransform(), bounds, physics and gameplay keep the simulated pose.
		// The override lives on the component, so it survives an implementation swap.
		UE_API void SetRenderTransformOverride(const FTransform& InWorldTransform);
		UE_API void ClearRenderTransformOverride();
		const TOptional<FTransform>& GetRenderTransformOverride() const
		{
			return RenderTransformOverride;
		}

		// True while the drawn pose differs from GetTransform(), through an override or an offset.
		UE_API bool HasRenderPoseOverride() const;

		// The transform the mesh is drawn with: the render override when set, else where the entity is drawn.
		// See UE::SceneGraphAPI::GetRenderGlobalFTransform.
		UE_API FTransform GetRenderTransform() const;

	protected:
		mutable FMeshEntityComponentEvent OnMaterialsChangedEvent;
		mutable FMeshEntityComponentEvent OnEnabledChangedEvent;

		/**
		 * To support interoperability with actor based content we need to treat components somewhat
		 * like data interfaces where the actual implementation can be abstracted away or optional.
		 */
		TPtr<bool> bWantsImplementation;
		TPtr<bool> Enabled;
		TUniquePtr<FMeshEntityComponentBaseImpl> Impl;
		FName ImplFactoryKey;

		FCustomPrimitiveData CustomPrimitiveData;

		// Client-only, never replicated: see SetRenderTransformOverride.
		TOptional<FTransform> RenderTransformOverride;

		/** Cache pointer of this entity transform component */
		TWeakObjectPtr<transform_component> TransformComponent;
		FUpdateConnector UpdatePhysicsTransformConnector;

		/** See GetMeshChangedConnector. Mutable, because the const getter registers it on first use. */
		mutable FUpdateConnector MeshChangedConnector;

		// Overlap events
		TVal<TInterfaceInstance<verse::listenable>> EntityEnteredEvent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TVal<TInterfaceInstance<verse::listenable>> EntityExitedEvent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		FUpdateConnector OverlapUpdateConnector;

		// Collision events
		TVal<TInterfaceInstance<verse::listenable>> CollisionEnteredEvent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TVal<TInterfaceInstance<verse::listenable>> CollisionEvent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TVal<TInterfaceInstance<verse::listenable>> CollisionExitedEvent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		FVerseCollisionEventDispatcher CollisionEventDispatcher;

		// Rigid body physics
		TObjectPtr<rigid_body> RigidBodyImpl;
		TUniquePtr<FMeshEntityComponentPhysicsImpl> PhysicsImpl;
		FName PhysicsImplFactoryKey;
		verse::TPtr<bool> CollidableInternal;
		verse::TPtr<bool> QueryableInternal;
		verse::TPtr<bool> VisibleInternal;
		verse::TPtr<bool> CanAffectNavigationInternal;

		// Predicted visibility: version in the size, value in the sign.
		verse::TPtr<int64> VisibleCounterInternal;
		FPredictedBool bVisiblePredicted{MakeWeakObjectPtr(this), [this]{ ApplyServerVisible(); }};

		// Slot-aligned material cache, runtime only, can contain nullptr's.
		TArray<TObjectPtr<verse::material>> Materials;

		// Slot materials can get snapshotted once per materials change, so the component registers as a snapshot consumer
		// (verse::material::RegisterSnapshotConsumer) of each cached wrapper while the component is initialized.
		// Registration pairs OnInitializedInternal with OnUninitializingInternal,
		// and follows OnMaterialsChanging and OnMaterialsChanged in between.
		// BeginDestroy unregisters whatever is still registered.
#if WITH_VERSE_ASSET_PATH_CHECKS
		void RegisterAsMaterialSnapshotConsumer();
		void UnregisterAsMaterialSnapshotConsumer();

		// The resolved mesh is baked into FMassStaticMeshFragment at initialization; a later path change on the wrapper is reported like the materials above.
		// Registration pairs OnInitializedInternal with OnUninitializingInternal.
		void RegisterAsMeshSnapshotConsumer();
		void UnregisterAsMeshSnapshotConsumer();

		// What was actually registered; not a reference reinstancing can swap.
		TArray<TWeakObjectPtr<material>> RegisteredMaterialSnapshots;
		TWeakObjectPtr<mesh> RegisteredMeshSnapshot;
#endif // WITH_VERSE_ASSET_PATH_CHECKS

		UE_API void FindOverlaps(float);

		TNonNullPtr<subscribable_event_intrnl> GetEntityEnteredEvent();
		TNonNullPtr<subscribable_event_intrnl> GetEntityExitedEvent();

		// Connects or disconnects the overlap update connector based on whether the component is queryable
		// and (when gated by cvar) whether anything is listening to the overlap events.
		void SetupOverlapConnector();

		subscribable_event_intrnl* GetCollisionEnteredEvent();
		subscribable_event_intrnl* GetCollisionExitedEvent();
		subscribable_event_intrnl* GetCollisionEvent();
		/** CollisionEnteredEvent, CollisionEvent and CollisionExitedEvent, in the order of CollisionEventListenerHandles. */
		TStaticArray<subscribable_event_intrnl*, 3> GetCollisionEvents();
		UE_API void OnCollision(FVerseRigidBody* RigidBody, const Chaos::FCollisionEventData& CollisionEventData);

		// When the physics implementation cannot raise the collision events, warns their listeners once, now and whenever they change.
		void SetupUnsupportedCollisionEventsWarning();
		void WarnCollisionEventListenersIfUnsupported();

		void OnEnableChanged();

		/** Signals MeshChangedConnector, if anything has registered it. */
		void SignalMeshChanged();

		/** Unregisters MeshChangedConnector, if it is registered. */
		void UnregisterMeshChangedConnector();

		// Bracket every write to Materials: OnMaterialsChanging before, OnMaterialsChanged after.
		void OnMaterialsChanging();
		void OnMaterialsChanged();

#if WITH_EDITOR
		// Consolidation, package reload, and force delete redirect the underlying UE asset of Mesh in place
		// (Verse.Assets.ClearAssetOnObjectForceDelete gates clearing on force delete and dropped-asset reload).
		// Re-syncs Impl Mass fragments, material cache, and cached bounds before the old asset is collected.
		void BindMeshAssetRedirected();
		void UnbindMeshAssetRedirected();
		void OnMeshAssetRedirected();
		TWeakObjectPtr<mesh> BoundMeshRedirect;
#endif // WITH_EDITOR

		// A client can apply a slot reference before the replicated path of its material, which leaves the slot resolved without the path.
		// The component listens for the path of each cached material while it is initialized, and resolves its materials again when one arrives.
		void BindMaterialPathReplicated();
		void UnbindMaterialPathReplicated();
		void OnMaterialPathReplicated();
		void OnVisualPropertyChanged();

		UE_API void OnRep_Enabled();
		UE_API void OnRep_CollidableInternal();
		UE_API void OnRep_QueryableInternal();
		UE_API void OnRep_VisibleInternal();
		UE_API void OnRep_CustomPrimitiveDataInternal();
		UE_API void OnRep_VisibleCounterInternal();

		// Client: shows the server's visibility, ending a prediction the server answered differently or never answered.
		void ApplyServerVisible();

		// Handles for the ListenersChanged callbacks registered on the entered/exited overlap events (server-side path,
		// only used when mesh_component.OverlapUpdateConnector.UpdateOnOverlapSubscriptionChanged is enabled).
		FDelegateHandle EntityEnteredOverlapListenerHandle;
		FDelegateHandle EntityExitedOverlapListenerHandle;

		// Handles for the client-side predicts func-cell registration listeners on the entered/exited overlap events.
		// On a client, overlap subscriptions arrive as <predicts> func cells, so these drive SetupOverlapConnector instead
		// of the events' ListenersChanged delegate. Removed in OnEndSimulationInternal() so a late registration can't
		// re-register OverlapUpdateConnector after simulation ends.
		FDelegateHandle EntityEnteredFuncRegisteredHandle;
		FDelegateHandle EntityExitedFuncRegisteredHandle;

		// Set once SetupOverlapConnector has warned a listener of the entered/exited overlap events that the physics
		// implementation cannot raise them, so each component warns once.
		bool bWarnedUnsupportedEntityOverlapEvents = false;

		// Handles for the ListenersChanged callbacks registered on the collision events while the physics implementation cannot
		// raise them. Removed in OnEndSimulationInternal().
		TStaticArray<FDelegateHandle, 3> CollisionEventListenerHandles;

		// Set once a listener of the collision events was warned that the physics implementation cannot raise them, so each
		// component warns once.
		bool bWarnedUnsupportedCollisionEvents = false;

		// Set once the component warned that the rigid_body_component of its entity cannot drive it, so each component warns once.
		bool bWarnedUnsupportedRigidBodyComponent = false;

		UE_API void OnPropertyChangedFromVerse(verse::string const& PropertyName);

		/////////////////////////////////////////////////////////////////////////////////
		// FN1 Internal Extensions BEGIN

		verse::TPtr<int64> TranslucencySortPriority;
		verse::TPtr<bool> HiddenInGame;
		verse::TPtr<bool> CastShadow;
		verse::TPtr<bool> CastShadowAsTwoSided;
		verse::TPtr<bool> CastHiddenShadow;
		verse::TPtr<bool> CastFarShadow;
		verse::TPtr<bool> CastInsetShadow;
		verse::TPtr<bool> CastContactShadow;
		verse::TPtr<bool> AffectDynamicIndirectLighting;
		verse::TPtr<bool> AffectIndirectLightingWhileHidden;
		verse::TPtr<bool> ReceivesDecals;
		verse::TPtr<bool> NeverDistanceCull;
		verse::TPtr<double> MaxDrawDistance;
		verse::TPtr<bool> RenderCustomDepth;
		verse::TPtr<int64> CustomDepthStencilValue;
		verse::TPtr<bool> AffectedByLightingChannel0;
		verse::TPtr<bool> AffectedByLightingChannel1;
		verse::TPtr<bool> AffectedByLightingChannel2;
		verse::TPtr<bool> VisibleInReflections;
		verse::TPtr<bool> VisibleInRayTracing;
		verse::TPtr<bool> EvaluateWorldPositionOffset;
		verse::TPtr<int64> WorldPositionOffsetDisableDistanceInternal;
		verse::TPtr<Edetail_mode> DetailMode;
		verse::TPtr<TArray<double>> CustomPrimitiveDataDefaultsInternal;
		// The runtime data written through the custom primitive data API, replicated (see MeshComponent.native.verse).
		// Never shrinks, so a defaults reset replicates zeroes beyond the elements covered by the defaults.
		verse::TPtr<TArray<double>> CustomPrimitiveDataInternal;
		static FDelegateHandle OnScalabilityChangedHandle;

		// At initialization: the server seeds the replicated runtime data from the defaults, then the replicated runtime data (or the
		// defaults, when empty: not yet received, or a client-local entity) is written over the start of the runtime store. The rest of the
		// store is kept, so empty defaults leave what sibling components may have written untouched.
		void InitializeCustomPrimitiveData();
		// Writes Values over the start of the runtime store, growing it as needed and keeping the slots past them. Returns whether it changed.
		bool OverlayCustomPrimitiveData(TConstArrayView<double> Values);
		// Copies the defaults into the runtime store, zeroing the slots past them but keeping the store's size (see player_primitive_data_component).
		void ResetCustomPrimitiveDataToDefaults();
		// Resets the runtime store and the replicated runtime data to the defaults and delivers it, after the defaults changed.
		void OnCustomPrimitiveDataDefaultsChanged();
		// Sets the replicated runtime data and marks it dirty when it changed.
		void SetReplicatedCustomPrimitiveData(TArray<double>&& InValues);
		// Delivers the runtime store to the presentation once the current transaction commits, also rebuilding it when the store became non-empty.
		void FlushCustomPrimitiveDataToSceneOnCommit(bool bBecameNonEmpty);

		// FN1 Internal Extensions END
		/////////////////////////////////////////////////////////////////////////////////

	private:
		// Reaches the private material cache helper below on behalf of the implementations, through its protected forwarder.
		friend struct ::FMeshEntityComponentBaseImpl;
		// Builds this component's entity metadata payload mappings. Only VisibleInternal, which is not public, is named with
		// GET_MEMBER_NAME_CHECKED, so its name is checked at compile time; every field, VisibleInternal included, matches a property of the
		// same name, which the mapping's record validation checks.
		friend struct FMeshComponentRecordMappings;
		// The entity metadata tests' record validation of this component, which names its private properties the same way.
		friend struct FMeshComponentMetaDataTestAccess;
		// Signals the mesh changed connector when a part's collision profile changes.
		friend class has_ue_physics_properties_impl;

		TVal<::FBoundedBox> CachedLocalBounds;

		// Whether Impl can answer GetLocalBounds now: it is in the world. A single primitive it exposes keeps answering with
		// the bounds it was last built with while a mesh compile has its render state out of the scene.
		bool CanQueryImplLocalBounds() const;

		// Re-caches CachedLocalBounds, the bounds this component falls back on while Impl is out of the world, when Impl can
		// answer and its bounds differ from the cached ones. Called whenever Impl enters or is about to leave the world, so
		// the fallback follows bounds that changed while it was in it.
		void RefreshCachedLocalBounds();

		// Synchronously and safely destroy the current Impl (drains render resources via the live, fully-typed
		// impl before freeing it). Use this instead of Impl.Reset() wherever the impl may be in-world.
		void DestroyImplSafely();

		// Moves the root object replication link of a slot from one wrapper to another while simulating on the server
		void RelinkMaterialReplication(material* OldMaterial, material* NewMaterial);

		void RefreshMaterialCache();

		// Writes each Verse material field into the slot it names. With bSkipNullFields, a field that holds nothing leaves
		// its slot's entry as it is instead of clearing it. A field the material slot class resolver maps to another class is
		// first replaced by a wrapper of that class.
		void OverlayMaterialFields(TArray<TObjectPtr<material>>& InOutMaterials, bool bSkipNullFields);

#if WITH_EDITOR
		// Remaps the material cache by slot name after the implementation reordered its material slots while staying
		// attached. OldMaterialSlotNames is index-parallel with the cache as it stood before the change. The cache is walked
		// by position, so an override set purely through SetMaterial (with no backing Verse field) survives the remap, and
		// the Verse material fields are then overlaid for the slots the remap cannot carry over.
		void RemapMaterialCache(TConstArrayView<FName> OldMaterialSlotNames);
#endif // WITH_EDITOR
		bool HasMeshParts();
		bool InitMeshParts();

		// Adds or removes the impl from the world to match UE::SceneGraph::MeshVisualization::ShouldAddToWorld (enabled, and the DetailMode
		// allowed by the r.DetailMode scalability tier) while the component is in the scene
		// If the impl stays in the world, calls its OnDetailModeChanged() instead
		void RefreshWorldPresence();

		// Bound to Scalability::OnScalabilitySettingsChanged so quality slider changes propagate in real time
		static void OnScalabilitySettingsChanged(const Scalability::FQualityLevels& NewLevels);

	};

} // verse

#undef UE_API
