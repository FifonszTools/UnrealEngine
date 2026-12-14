// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Collision/CollisionVolume.h"
#include "Collision/CollisionMaterial.h"
#include "Collision/CollisionQuery.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Templates/UniquePtr.h"
#include "UObject/ObjectKey.h"
#include "UpdateConnector.h"
#include "SceneGraph.has_collision.gen.h"
#include "SceneGraph.has_collision_impl.gen.h"

#define UE_API COMPONENT_API

namespace Chaos
{
	struct FCollisionEventData;
	struct FMaterialHandle;
}

namespace verse
{
	class component;
	class mesh_component;
	class mesh_part;
	class mesh_part_collision_element;
	class listenable;
	class subscribable_event_intrnl;
	class FVerseRigidBody;
	class FVersePhysicsScene;
	class has_ue_physics_properties_impl;

	class has_collision_impl : public UObject
	{
		HAS_COLLISION_IMPL_DEF();

	public:

		// Keeps alive what the cross-frame tracking below names, since it lives in plain members rather
		// than UPROPERTYs: the entities, mesh_components and mesh_parts held as identity, plus - via a
		// reflected property walk, see the definition - the objects owned by the retained overlap_hits.
		//
		// Deliberately reports pending-kill objects too: skipping them would let them be freed while the
		// tracking still points at them, and those pointers have no staleness detection. Validity is
		// checked where an exit hit is built instead.
		UE_API static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

		// Verse API
		UE_API bool GetCollidableImpl() const;
		UE_API void SetCollidableImpl(bool In);
		UE_API void OnRep_IsCollidableInternal();

		UE_API void GetCollisionMaterialImpl(collision_material& Out) const;
		UE_API void SetCollisionMaterialImpl(collision_material const& In);
		UE_API void OnRep_CollisionMaterialInternal();

		TVal<TInterfaceInstance<listenable>> CollisionEnteredEventImpl{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TVal<TInterfaceInstance<listenable>> CollisionEventImpl{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TVal<TInterfaceInstance<listenable>> CollisionExitedEventImpl{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TVal<TInterfaceInstance<listenable>> OverlapEnteredEventImpl{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TVal<TInterfaceInstance<listenable>> OverlapExitedEventImpl{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TPtr<bool> IsCollidableInternal;
		TPtr<collision_material> CollisionMaterialInternal;

	protected:

		// called when the owning mesh component is initialized
		friend class mesh_part;
		UE_API void OnInitializedInternal();
		UE_API void OnBeginSimulationInternal();
		UE_API void OnEndSimulationInternal();

		// Boilerplate to have in order to make replication work
		UE_API bool IsSupportedForNetworking() const override;

	private:

		// "delegate handle" for a per-frame tick which we'll use to signal overlaps
		FUpdateConnector OverlapUpdateConnector;

		// Called per frame when collision is enabled to update overlap callbacks
		UE_API void FindOverlaps(float);

		// Overlaps with this object from the previous frame, keyed by the target mesh that was hit. The
		// source side is not part of the key: within one FindOverlaps call every body comes from Owner's
		// mesh_component (see FMeshPartPhysicsAssociation::FBodyIterator), so it is constant.
		TMap<verse::mesh_part_handle_data, verse::overlap_hit, FDefaultSetAllocator, TMeshPartHandleDataIdentityKeyFuncs<verse::overlap_hit>> OldOverlaps;

		// One target mesh_part's worth of a collision with one component.
		struct FPartCollision
		{
			// Retained across frames so an exit can be rebuilt from it.
			mesh_part_handle_data TargetMeshPartHandleData;

			// This frame's hits, cleared once signalled so their handles aren't held unreported to GC.
			TArray<collision_hit> Hits;
		};

		struct FCollision
		{
			// Keyed by target mesh_part. The null key holds hits that map to no part, as a key rather than
			// a separate array so they take part in the same enter/continue/exit diff; an array cannot be
			// diffed, which is why they previously only ever reported "continue".
			TMap<TObjectPtr<mesh_part>, FPartCollision> MeshPartHits;

			// Strong references to the key's objects, so a Verse component removed from a live entity stays
			// alive until its exit is built. Reported by reference, so GC nulls them once marked garbage.
			TObjectPtr<UObject> TargetObject;
			TObjectPtr<UObject> BodyOwner;

			// The proxies of the contact, kept to ask whether each still is that body and whether the far one
			// sleeps. A part with several bodies can touch one target from more than one of them. Never
			// dereferenced here: the scene registries are checked first.
			TArray<const IPhysicsProxyBase*, TInlineAllocator<2>> SourceProxies;
			const IPhysicsProxyBase* TargetProxy = nullptr;
		};

		// Collision event handling
		void OnCollisionCallback(FVerseRigidBody* RigidBody, const Chaos::FCollisionEventData& CollisionEventData);
		void UpdateCurrCollisions(const Chaos::FCollisionEventData& CollisionEventData);

		// One exit per target mesh_part of a collision that has ended, rebuilt from the recorded target
		// rather than replayed - see MakeCollisionExitHit.
		void SignalCollisionExits(subscribable_event_intrnl& CollisionExitedEventSubscribable, const FCollisionTargetId& TargetId, const FCollision& Collision, const FHitPlaceholders& Placeholders) const;

		// Drops all cross-frame overlap and collision tracking. Call whenever the per-frame updates
		// that would otherwise retire those entries stop running. Defers while bSignallingContacts.
		void ResetTrackedContacts();

		// Keyed by the far body a contact resolved to - a Verse component, or an actor's primitive
		// component and body - by identity, so a destroyed target still matches its entry.
		TMap<FCollisionTargetId, FCollision> CurrCollisions;
		TMap<FCollisionTargetId, FCollision> PrevCollisions;

		// Stores if we just began having subscribers to collision events
		bool bPrimeCollisionStateOnNextCallback = false;

		// Set while FindOverlaps or OnCollisionCallback is signalling Verse. Signal invokes subscribers
		// inline, so "disable my collision when I get hit" reaches ResetTrackedContacts while those
		// passes still hold iterators and raw pointers into the containers above. It defers to this flag
		// instead of freeing that storage mid-iteration; the pass applies it when done.
		bool bSignallingContacts = false;
		bool bResetTrackedContactsPending = false;

		// The owning mesh_part, set in Verse by its field initializer (InitializerSelf).
		TVal<TNonNullPtr<verse::mesh_part>> Owner{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };

		// Set by OnInitializedInternal. Before that the part has no physics association, so the OnRep_ functions
		// defer their work to OnInitializedInternal.
		bool bInitialized = false;

		// True once OnInitializedInternal has run. As a precaution, ensures and returns false while Owner or its
		// mesh_component is null, which InitializerSelf should prevent.
		// TODO: Remove the Owner check once the ensure has stayed silent in production for a while.
		bool IsInitialized() const;

		bool bPendingIsCollidableRep = false;
		bool bPendingCollisionMaterialRep = false;

		bool bPendingCollisionMaterialPhysicsActor = false;

		// The pending material replay, the replicated snapshots and the overlap tick. Runs once per simulation: at begin
		// simulation, or once no physics body of the owner waits for Mass.
		void ApplyBeginSimulationState();
		// The material write that waited for a physics actor.
		void ReplayPendingPhysicsActorWrites();
		// Called by the owning mesh_part once no physics body of the owner waits for Mass, each time a body waited.
		void OnNoPhysicsBodyPending();
		bool bBeginSimulationStateApplied = false;

		// Temporary material registered with the chaos material manager.
		// TODO: Find a scheme for sharing materials between identical instances
		TUniquePtr<Chaos::FMaterialHandle> ChaosMaterialHandle;

		static void ApplyChaosMaterialHandleToShapes(TObjectPtr<mesh_part> Owner, TUniquePtr<Chaos::FMaterialHandle>& ChaosMaterialHandle, const IVerseCollisionMaterial& CollisionMaterial);
		static void InitCollisionMaterialFromChaosMaterial(TObjectPtr<mesh_part> Owner, IVerseCollisionMaterial& Out);

		friend has_ue_physics_properties_impl;
	};
} // namespace verse

#undef UE_API
