// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SceneGraph.has_dynamics.gen.h"
#include "SceneGraph.has_dynamics_impl.gen.h"
#include "SpatialMath/Vector3.h"
#include "Templates/Function.h"

#define UE_API COMPONENT_API

namespace verse
{
	class replication_component;
	class mesh_part;

	class has_dynamics_impl : public UObject
	{
		HAS_DYNAMICS_IMPL_DEF();

	protected:

		// called when the owning mesh component is initialized
		friend class mesh_part;
		void UE_API OnInitializedInternal();
		void UE_API OnBeginSimulationInternal();

		// Boilerplate to have in order to make replication work
		bool UE_API IsSupportedForNetworking() const override;

	public:

		// Verse API (documented in verse)
		bool UE_API GetDynamicImpl() const;
		void UE_API SetDynamicImpl(bool In);
		void UE_API ApplyLinearImpulseImpl(::FVVector3 const& LinearImpulse);
		void UE_API ApplyAngularImpulseImpl(::FVVector3 const& AngularImpulse);
		void UE_API GetLinearVelocityImpl(::FVVector3&) const;
		void UE_API SetLinearVelocityImpl(::FVVector3 const& LinearVelocity);
		void UE_API GetAngularVelocityImpl(::FVVector3&) const;
		void UE_API SetAngularVelocityImpl(::FVVector3 const& AngularVelocity);
		void UE_API ApplyForceImpl(::FVVector3 const& Force);
		void UE_API ApplyTorqueImpl(::FVVector3 const& Torque);
		void UE_API ApplyLinearImpulseAtPositionImpl(::FVVector3 const& LinearImpulse, ::FVVector3 const& Position);
		void UE_API ApplyForceAtPositionImpl(::FVVector3 const& Force, ::FVVector3 const& Position);
		void UE_API GetVelocityAtPositionImpl(::FVVector3 const& Position, ::FVVector3& Out) const;
		double UE_API GetMassImpl() const;
		double UE_API GetMaxLinearVelocityImpl() const;
		void UE_API SetMaxLinearVelocityImpl(double MaxLinearVelocity);
		double UE_API GetMaxAngularVelocityImpl() const;
		void UE_API SetMaxAngularVelocityImpl(double MaxAngularVelocity);
		void UE_API GetCenterOfMassPositionImpl(::FVVector3& Out) const;

	private:

		// Apply the IsDynamicInternal state to this part's actual bodies,
		// making them dynamic or kinematic.
		void ApplyIsDynamicToBodies();

		// The owning mesh_part, set in Verse by its field initializer (InitializerSelf).
		TVal<TNonNullPtr<verse::mesh_part>> Owner{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };

		// Set by OnInitializedInternal. Until then the part has no bodies, so only SetDynamicImpl has an effect: it
		// stores its value for OnInitializedInternal to apply.
		bool bInitialized = false;

		// True once OnInitializedInternal has run. As a precaution, ensures and returns false while Owner or its
		// mesh_component is null, which InitializerSelf should prevent.
		// TODO: Remove the Owner check once the ensure has stayed silent in production for a while.
		bool IsInitialized() const;

		// On server: set to true the first time a value is manually set with SetDynamicImpl
		// On client: Set to true the first time a replicated value is received
		bool bIsDynamic_ValueSet = false;

		// Internal replicated data
		verse::TPtr<bool> IsDynamicInternal;
		void UE_API OnRep_IsDynamicInternal();

		// A motion write made while a body of the owner waits for Mass to create its physics body
		// (SceneGraph.Mass.BodyInstancesInitialization.Enabled) finds no physics body to change. The owning mesh_part keeps
		// it until the bodies have one, where it would reach a body then: a body of the owner is dynamic and a body of the
		// owner waits. True when the write was kept.
		bool QueuePendingMotionWrite(TFunction<void()> Write);
	};
}

#undef UE_API