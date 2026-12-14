// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Collision/CollisionVolume.h"
#include "Containers/Array.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "SceneGraph.mesh_part.gen.h"
#include "SceneGraph.has_mesh_part_support.gen.h"

#define UE_API COMPONENT_API

class UMeshPartAssetUserData;

namespace verse
{
	class mesh_component;
	class FMeshPartPhysicsAssociation;
	class FPendingPhysicsBodyBinding;

	class mesh_part : public UObject
	{
		MESH_PART_DEF();

	protected:
		friend class mesh_component;

		// Initialization function called by mesh_component when it is initialized
		void OnInitializedInternal(const FName InName);
		void OnBeginSimulationInternal();
		void OnEndSimulationInternal();

		bool UE_API IsSupportedForNetworking() const override;

	public:

		// Name of this mesh part
		// NOTE: This is useful to have, but is mostly for debug info.
		//       Should we compile it out of shipping?
		FName Name;

		// Verse API
		void UE_API GetMeshPartTransform(::FVTransform&) const;

		// The owning mesh_component, set in Verse by its field initializer (InitializerSelf).
		TVal<TNonNullPtr<verse::mesh_component>> Owner{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TVal<TNonNullPtr<verse::has_collision_impl>> HasCollisionImpl{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TVal<TNonNullPtr<verse::has_dynamics_impl>> HasDynamicsImpl{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TVal<TNonNullPtr<verse::has_ue_physics_properties_impl>> HasUEPhysicsPropertiesImpl{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		TVal<TNonNullPtr<verse::has_origin_impl>> HasOriginImpl{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		void UE_API ApplyShow(bool bNewShown);

		// True while a body of this part waits for Mass to create its physics body
		// (SceneGraph.Mass.BodyInstancesInitialization.Enabled). Begin-simulation state that reads the physics body, and the
		// motion writes made meanwhile, wait for it.
		UE_API bool IsPhysicsBodyPending() const;

		// True once BeginSimulation bound the bodies (Mass may defer them): the has_collision and has_ue_physics_properties
		// writes that wait for a physics actor are replayed on the body the part gets next.
		UE_API bool ReplaysPendingPhysicsWrites() const;

		// Internal
		TUniquePtr<verse::FMeshPartPhysicsAssociation> PhysicsAssociation;

		FName OriginSocketName;

		// A mesh_part can map to several material slots
		TArray<FName> HideMaterialSlotNames;

	protected:

		const UMeshPartAssetUserData* GetAssetUserData() const;

		// diagnosable implementation.
		UE_API TNonNullPtr<verse::diagnostic> GetDiagnostic() const;

	private:
		friend class has_dynamics_impl;
		friend class has_ue_physics_properties_impl;

		// Keeps a write of has_dynamics or has_ue_physics_properties, made while IsPhysicsBodyPending(), until no body waits for
		// Mass, then runs the kept writes in call order, in one queue across the interfaces. The kept writes are dropped when a
		// waiting body leaves the scene, as the body it gets when it returns starts over, and when the simulation ends.
		// TODO: writes before BeginSimulation are not kept; two parts of one body replay part by part; a client's <predicts>
		// context is not restored at replay (the server frame target is).
		// BH-RULE: The TODO above lists accepted design limits: no writes before BeginSimulation, part-by-part replay, no predicts context at replay.
		// The queue is emptied when the simulation ends or a waiting body leaves Mass and replays only while the part is valid,
		// so a queued write may capture this.
		void QueuePendingMotionWrite(TFunction<void()> Write);

		// The interfaces apply their begin-simulation state in order: collision, then UE physics properties. The kept writes
		// run after them.
		void OnNoPhysicsBodyPending();
		void OnPendingPhysicsBodyLeft();
		void ReplayPendingMotionWrites();

		// Bound for the whole simulation: a body waits for Mass again each time it returns to the scene. A shared pointer,
		// as the generated class code destroys members inline and the binding's type is private to the module.
		TSharedPtr<FPendingPhysicsBodyBinding> PendingPhysicsBodies;
		TArray<TFunction<void()>> PendingMotionWrites;
	};
}

#undef UE_API
