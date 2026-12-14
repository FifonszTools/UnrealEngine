// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "ScopedServerFrameTarget.h"
#include "SpatialMath/Rotation.h"
#include "SpatialMath/Vector3.h"
#include "Templates/Function.h"
#include "UE_CollisionMaterial.h"
#include "Assets.material_like.gen.h"
#include "SceneGraph.has_ue_physics_properties.gen.h"
#include "SceneGraph.has_ue_physics_properties_impl.gen.h"
#include "SceneGraph.ue_phys_sleep_type.gen.h"

#define UE_API COMPONENT_API

class UWorld;

namespace Chaos
{
	struct FMaterialHandle;
	class FSingleParticlePhysicsProxy;
}

namespace verse
{
	class mesh_part;

	class has_ue_physics_properties_impl : public UObject
	{
		HAS_UE_PHYSICS_PROPERTIES_IMPL_DEF();

	protected:

		// called when the owning mesh component is initialized
		friend class mesh_part;
		UE_API void OnInitializedInternal();
		UE_API void OnBeginSimulationInternal();

		// Boilerplate to have in order to make replication work
		UE_API bool IsSupportedForNetworking() const override;

	public:

		// Verse API
		UE_API bool GetGravityEnabledImpl() const;
		UE_API void SetGravityEnabledImpl(bool In);
		UE_API int64 GetGravityGroupIndexImpl() const;
		UE_API void SetGravityGroupIndexImpl(int64 In);
		UE_API string  GetCollisionProfileNameImpl() const;
		UE_API void SetCollisionProfileNameImpl(string const& In);
		UE_API Eue_phys_sleep_type GetSleepTypeImpl() const;
		UE_API void SetSleepTypeImpl(Eue_phys_sleep_type In);
		UE_API double GetLinearEtherDragImpl() const;
		UE_API void SetLinearEtherDragImpl(double In);
		UE_API bool GetStartAwakeImpl() const;
		UE_API void SetStartAwakeImpl(bool In);
		UE_API double GetMassOverrideImpl() const;
		UE_API void SetMassOverrideImpl(double In);
		UE_API double GetMaxAngularVelocityDegsImpl() const;
		UE_API void SetMaxAngularVelocityDegsImpl(double In);
		UE_API bool GetOverridesMaxAngularVelocityImpl() const;
		UE_API void SetOverridesMaxAngularVelocityImpl(bool In);
		UE_API bool GetUseCCDImpl() const;
		UE_API void SetUseCCDImpl(bool In);
		UE_API void GetUE_CollisionMaterialImpl(ue_collision_material&) const;
		UE_API void SetUE_CollisionMaterialImpl(ue_collision_material const& In);
		UE_API void UpdateMassPropertiesImpl();
		UE_API void SetPhysicsTransformImpl(const FVVector3& InTranslation, const FVRotation& InRotation);
		UE_API void SetLinearVelocityImpl(const FVVector3& InVelocity);
		UE_API void SetAngularVelocityImpl(const FVVector3& InVelocity);

		/**
		 * Game thread. Bound by a game that sends a body's SetPhysicsTransform write another way, for example as a networked physics action that the
		 * client and the server apply on the same frame and that a resimulation replays. Returns true when it took the write, which skips the physics command.
		 */
		DECLARE_DELEGATE_RetVal_FourParams(bool, FOverridePhysicsTransformWrite, UWorld& /*World*/, Chaos::FSingleParticlePhysicsProxy& /*Proxy*/, const FVector& /*Translation*/, const FQuat& /*Rotation*/);
		static UE_API FOverridePhysicsTransformWrite& OnOverridePhysicsTransformWrite();

	private:

		// The owning mesh_part, set in Verse by its field initializer (InitializerSelf).
		TVal<TNonNullPtr<verse::mesh_part>> Owner{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };

		// Set by OnInitializedInternal. Until then the part has no bodies: property setters store their values for
		// OnInitializedInternal to apply, and the transform and velocity setters do nothing.
		bool bInitialized = false;

		// True once OnInitializedInternal has run. As a precaution, ensures and returns false while Owner or its
		// mesh_component is null, which InitializerSelf should prevent.
		// TODO: Remove the Owner check once the ensure has stayed silent in production for a while.
		bool IsInitialized() const;

		// Like has_collision_impl's ChaosMaterialHandle. If has_collision_impl changes how it handles material handles, this should change too. 
		TUniquePtr<Chaos::FMaterialHandle> ChaosMaterialHandle;

		bool bPendingCollisionProfileNameRep = false;
		bool bPendingGravityEnabledRep = false;
		bool bPendingGravityGroupIndexRep = false;
		bool bPendingLinearEtherDragRep = false;
		bool bPendingMassOverrideRep = false;
		bool bPendingMaxAngularVelocityDegsRep = false;
		bool bPendingOverridesMaxAngularVelocityRep = false;
		bool bPendingSleepTypeRep = false;
		bool bPendingStartAwakeRep = false;
		bool bPendingUECollisionMaterialRep = false;
		bool bPendingUseCCDRep = false;

		bool bPendingCollisionProfileNamePhysicsActor = false;
		bool bPendingGravityEnabledPhysicsActor = false;
		bool bPendingGravityGroupIndexPhysicsActor = false;
		bool bPendingLinearEtherDragPhysicsActor = false;
		bool bPendingMaxAngularVelocityDegsPhysicsActor = false;
		bool bPendingUECollisionMaterialPhysicsActor = false;
		bool bPendingUpdateMassPropertiesPhysicsActor = false;

		bool bPendingUpdateMassProperties = false;

		// Replays the writes that waited for a physics actor, seeds the replicated values from the bodies and runs the
		// pending mass-property update. Runs once per simulation: at begin simulation, or once no physics body of the
		// owner waits for Mass.
		void ApplyBeginSimulationState();
		// The property writes that waited for a physics actor, and the mass-property update that waited for one.
		void ReplayPendingPhysicsActorWrites();
		void ReplayPendingUpdateMassProperties();
		// Called by the owning mesh_part once no physics body of the owner waits for Mass, each time a body waited.
		void OnNoPhysicsBodyPending();
		bool bBeginSimulationStateApplied = false;

		// A physics-transform or velocity write made while a body of the owner waits for Mass has no physics actor to go
		// to. The owning mesh_part keeps it until the body has one. True when the write was kept.
		bool QueuePendingMotionWrite(TFunction<void()> Write);

		UE_API void OnRep_GravityEnabledInternal();
		UE_API void OnRep_GravityGroupIndexInternal();
		UE_API void OnRep_CollisionProfileNameInternal();
		UE_API void OnRep_SleepTypeInternal();
		UE_API void OnRep_SleepTypeSetInternal();
		UE_API void OnRep_LinearEtherDragInternal();
		UE_API void OnRep_StartAwakeInternal();
		UE_API void OnRep_MassOverrideInternal();
		UE_API void OnRep_MaxAngularVelocityDegsInternal();
		UE_API void OnRep_OverridesMaxAngularVelocityInternal();
		UE_API void OnRep_UseCCDInternal();
		UE_API void OnRep_UE_CollisionMaterialInternal();

		TPtr<bool> GravityEnabledInternal;
		TPtr<int64> GravityGroupIndexInternal;
		TPtr<string> CollisionProfileNameInternal;
		TPtr<Eue_phys_sleep_type> SleepTypeInternal;
		// True once a creator wrote SleepTypeInternal. The value alone cannot tell an explicit MaterialSleep
		// from the default, and only an explicit value may win over the body's default.
		TPtr<bool> SleepTypeSetInternal;
		TPtr<double> LinearEtherDragInternal;
		TPtr<bool> StartAwakeInternal;
		TPtr<double> MassOverrideInternal;
		TPtr<double> MaxAngularVelocityDegsInternal;
		TPtr<bool> OverridesMaxAngularVelocityInternal;
		TPtr<bool> UseCCDInternal;
		TPtr<ue_collision_material> UE_CollisionMaterialInternal;
	};
} // namespace verse

#undef UE_API
