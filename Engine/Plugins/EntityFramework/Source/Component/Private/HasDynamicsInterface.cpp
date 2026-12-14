// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HasDynamicsInterface.h"

#include "Component.gen.h"
#include "SceneGraph.has_dynamics.gen.ipp"
#include "SceneGraph.has_dynamics_impl.gen.ipp"

#include "Chaos/Utilities.h"
#include "Engine/EngineTypes.h"
#include "Math/UnitConversion.h"
#include "MeshEntityComponent.h"
#include "MeshPart.h"
#include "MeshPartPhysicsAssociation.h"
#include "PhysicsEngine/AggregateGeom.h"
#include "PhysicsEngine/BodySetup.h"
#include "SceneGraphNetAPI.h"
#include "Physics/BodyGroupDynamics.h"
#include "Physics/PhysicsInputValidation.h"
#include "Physics/VerseRigidBody.h"
#include "PhysicsReplicationEntityComponent.h"

#include <limits>

// BH-RULE: Queued motion writes replay in call order; a transform then a velocity write reach Chaos in the same order as two calls on a live body.

// The has_dynamics functions treat the physics bodies of a mesh part as one aggregate body: a single body with their
// total mass, combined center of mass and combined inertia. With more than one body, a function reads or changes the
// motion of the aggregate body (see BodyGroupDynamics.h).
// Kinematic bodies are part of the aggregate body, with the mass and inertia that they would have if they were dynamic.
// The functions that change motion calculate the change for the whole aggregate body, but they change only the dynamic
// bodies. They skip kinematic bodies when they apply impulses, forces and torques, and when they set velocities. So
// kinematic bodies keep their own motion.
// A mesh part gets a physics body (a particle in the physics engine) only when it first has collision or queries, or
// becomes dynamic (see FVerseRigidBody::UpdateBodyInstance). Before that, the functions for motion and mass treat the
// part as having no physics body: getters return NaN and the functions that change motion have no effect.
// These interface functions convert all values from the standard meta-verse units to a common set
// of units in the engine, so that velocities, forces and impulses are consistent with positions and transforms.

namespace verse
{
	HAS_DYNAMICS_IMPL_IMPL();

	namespace
	{
		// The number of physics bodies that the arrays in these functions hold without a heap allocation. A function
		// that handles a mesh part with more bodies than this makes heap allocations on every call.
		constexpr int32 InlineBodyCount = 4;

		// The has_dynamics getters return NaN when they cannot calculate a result, because Verse functions in
		// this API cannot fail. Do not store this value in an FVector: the NaN diagnostic in FVector reports it as an
		// error in builds that enable that diagnostic.
		constexpr double GetterFailureValue = std::numeric_limits<double>::quiet_NaN();

		FVVector3 MakeGetterFailureVector()
		{
			return VerseSpatialMath::CreateVector3(GetterFailureValue, GetterFailureValue, GetterFailureValue);
		}

		bool IsFiniteVector(const FVector& Vector)
		{
			return FMath::IsFinite(Vector.X) && FMath::IsFinite(Vector.Y) && FMath::IsFinite(Vector.Z);
		}

		bool IsFiniteVector(const FVVector3& Vector)
		{
			return FMath::IsFinite(Vector.Left) && FMath::IsFinite(Vector.Up) && FMath::IsFinite(Vector.Forward);
		}

		// Returns true if a speed limit in engine units means no limit. The physics interface stores the square of the
		// limit, so it treats a limit larger than the square root of the largest float as no limit (see
		// FChaosEngineInterface::SetMaxLinearVelocity_AssumesLocked).
		bool IsNoSpeedLimit(double EngineLimit)
		{
			return EngineLimit > FMath::Sqrt(TNumericLimits<float>::Max());
		}

		// The engine value that the setters use for no limit. It is larger than the threshold in IsNoSpeedLimit, and
		// small enough that a conversion between radians and degrees in FBodyInstance stays finite.
		constexpr float NoSpeedLimitEngineValue = 1e30f;

		// Converts a speed limit from Verse units to engine units. Inf means no limit, and becomes
		// NoSpeedLimitEngineValue. Returns false, and reports the rejected input, if Limit is NaN or negative.
		bool ConvertSpeedLimit(
			const UObject* Owner, const TCHAR* FunctionName, const TCHAR* ParameterName, double Limit,
			double EngineUnitsPerVerseUnit, float& OutEngineLimit)
		{
			if (FMath::IsNaN(Limit) || Limit < 0.0)
			{
				PhysicsInputValidation::ReportRejectedInput(Owner, FunctionName,
					FString::Printf(TEXT("%s (%f) is NaN or negative"), ParameterName, Limit));
				return false;
			}

			const double EngineLimit = Limit * EngineUnitsPerVerseUnit;
			OutEngineLimit = IsNoSpeedLimit(EngineLimit) ? NoSpeedLimitEngineValue : static_cast<float>(EngineLimit);
			return true;
		}

		// Converts a speed limit from engine units to Verse units. Returns Inf if the limit means no limit.
		double ConvertSpeedLimitToVerse(double EngineLimit, double VerseUnitsPerEngineUnit)
		{
			if (IsNoSpeedLimit(EngineLimit))
			{
				return std::numeric_limits<double>::infinity();
			}
			return EngineLimit * VerseUnitsPerEngineUnit;
		}

		using FAssociatedBodies = TArray<FVerseRigidBody*, TInlineAllocator<InlineBodyCount>>;

		// Returns all the bodies that are associated with Part, including bodies that have no physics body yet. Use
		// this for state that is stored on the body instance, such as the dynamic state and the speed limits.
		FAssociatedBodies GetAssociatedRigidBodies(const TObjectPtr<mesh_part>& Part)
		{
			FAssociatedBodies Bodies;
			for (const FMeshPartPhysicsAssociation::FPerBodyAccessor PerRigidBody :
				FMeshPartPhysicsAssociation::GetBodies(Part))
			{
				if (PerRigidBody.bBodyAssociated && PerRigidBody.RigidBody)
				{
					// The has_dynamics functions require each body to appear here only once. A body that appears twice
					// would count twice in the mass and inertia of the aggregate body, and would get its share of each
					// change twice. This code does not check for duplicates, because the check costs time on every
					// call. FMeshPartPhysicsAssociation must guarantee that each associated body appears once.
					// Note: it does not do this yet. Its constructor does not merge body associations that have the
					// same body index, and FBodyIterator returns the one FVerseRigidBody of the mesh component for
					// every entry.
					Bodies.Add(PerRigidBody.RigidBody);
				}
			}
			return Bodies;
		}

		// Returns the bodies that are associated with Part and have a physics body. Use this for motion and mass, which
		// need the physics body.
		FAssociatedBodies GetRigidBodiesWithPhysicsBody(const TObjectPtr<mesh_part>& Part)
		{
			FAssociatedBodies Bodies = GetAssociatedRigidBodies(Part);
			Bodies.RemoveAll([](const FVerseRigidBody* Body) { return !Body->HasPhysicsBody(); });
			return Bodies;
		}

		// Returns true if Bodies is not empty and every body is dynamic. A sleeping body counts as dynamic.
		bool AreAllBodiesDynamic(const FAssociatedBodies& Bodies)
		{
			if (Bodies.IsEmpty())
			{
				return false;
			}

			for (const FVerseRigidBody* Body : Bodies)
			{
				if (!Body->GetIsDynamic())
				{
					return false;
				}
			}
			return true;
		}

		// The state of each body of a mesh part, and of their aggregate body
		struct FBodyGroup
		{
			TArray<BodyGroupDynamics::FBodyState, TInlineAllocator<InlineBodyCount>> BodyStates;
			BodyGroupDynamics::FGroupState State;
		};

		using BodyGroupDynamics::ERequiredGroupState;

		// Reads the state of each body into OutGroup, and calculates the state of their aggregate body. Any previous
		// contents of OutGroup are replaced. With ERequiredGroupState::Linear, the body inertia is not read and the
		// angular values are not calculated, which costs much less. Note that kinematic bodies report their "dynamic
		// mass".
		void GatherBodyGroup(const FAssociatedBodies& Bodies, ERequiredGroupState RequiredState, FBodyGroup& OutGroup)
		{
			OutGroup.BodyStates.Reset(Bodies.Num()); // Note that this doesn't clear any reserved allocation
			for (const FVerseRigidBody* Body : Bodies)
			{
				BodyGroupDynamics::FBodyState& BodyState = OutGroup.BodyStates.AddDefaulted_GetRef();
				// Note that kinematics return the mass the body would have if dynamic
				BodyState.Mass = Body->GetMassInKg();
				BodyState.CenterOfMass = Body->GetGlobalMassTranslation();
				BodyState.LinearVelocity = Body->GetLinearVelocity();
				if (RequiredState == ERequiredGroupState::LinearAndAngular)
				{
					BodyState.AngularVelocity = Body->GetAngularVelocity();
					BodyState.WorldInertia = Chaos::Utilities::ComputeWorldSpaceInertia(
						Body->GetBodyInstance().GetMassSpaceToWorldSpace().GetRotation(),
						Chaos::FMatrix33(Body->GetInertia()));
				}
			}
			OutGroup.State = BodyGroupDynamics::CalculateGroupState(OutGroup.BodyStates, RequiredState);
		}

		// Gathers the group state for a function that changes the motion of the bodies. Returns false if the function
		// must make no change: because there are no bodies, or because the group values that the function needs are not
		// valid. The second case is reported as a rejected call. Kinematic bodies are included, with their "dynamic
		// mass".
		bool GatherValidatedBodyGroup(
			const UObject* Owner, const TCHAR* FunctionName, const FAssociatedBodies& Bodies,
			ERequiredGroupState RequiredState, FBodyGroup& OutGroup)
		{
			if (Bodies.IsEmpty())
			{
				return false;
			}

			GatherBodyGroup(Bodies, RequiredState, OutGroup);
			if (!OutGroup.State.bHasValidMass)
			{
				PhysicsInputValidation::ReportRejectedInput(
					Owner, FunctionName,
					TEXT("the total mass of the physics bodies is too small for the physics engine to combine their ")
					TEXT("mass properties"));
				return false;
			}
			if (RequiredState == ERequiredGroupState::LinearAndAngular && !OutGroup.State.bHasValidInertia)
			{
				PhysicsInputValidation::ReportRejectedInput(
					Owner, FunctionName,
					TEXT("the combined inertia of the physics bodies is too close to singular to invert accurately"));
				return false;
			}
			return true;
		}

		// One linear and angular value for each body
		using FPerBodyValues = TArray<BodyGroupDynamics::FBodyLinearAngular, TInlineAllocator<InlineBodyCount>>;

		// Returns true if every value for every body is finite. Otherwise reports one rejected call and returns false.
		// Check all the values before any are applied, so that a rejected call changes no body.
		bool ValidateCalculatedPerBodyValues(
			const UObject* Owner, const TCHAR* FunctionName, const FPerBodyValues& Values)
		{
			for (const BodyGroupDynamics::FBodyLinearAngular& Value : Values)
			{
				if (!PhysicsInputValidation::ValidateCalculatedFinite(Owner, FunctionName, Value.Linear)
					|| !PhysicsInputValidation::ValidateCalculatedFinite(Owner, FunctionName, Value.Angular))
				{
					return false;
				}
			}
			return true;
		}
	}

	bool has_dynamics_impl::IsInitialized() const
	{
		return ensure(Owner.Get().IsInitialized() && Owner->Owner.Get().IsInitialized()) && bInitialized;
	}

	void has_dynamics_impl::OnInitializedInternal()
	{
		bInitialized = true;

		// Replicate ourselves
		mesh_component* MeshComponent = Owner->Owner;
		UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(MeshComponent, this);

		// A value arrived from replication before we were initialized,
		// OR was manually set by a verse user. Apply the value we received
		if (bIsDynamic_ValueSet)
		{
			ApplyIsDynamicToBodies();
		}
	}

	void has_dynamics_impl::OnBeginSimulationInternal()
	{
		// A replicated value always wins on clients.
		// A manually set value always wins on servers.
		if (bIsDynamic_ValueSet)
		{
			ApplyIsDynamicToBodies();
		}
		else
		{
			// Nothing has written to the value yet, so initialize internal state to whatever the
			// bodies were authored with.
			IsDynamicInternal.Set(GetDynamicImpl(), this);
		}
	}

	// TODO: Take the write as a template and build the TFunction only when it is queued, so the direct path allocates nothing.
	bool has_dynamics_impl::QueuePendingMotionWrite(TFunction<void()> Write)
	{
		if (!Owner->IsPhysicsBodyPending())
		{
			return false;
		}
		// Kept only where the write would reach a body once Mass creates it. The functions below change the dynamic bodies
		// that have a physics body, so a part whose bodies are all kinematic, or none of which waits, takes the direct way.
		const FAssociatedBodies Bodies = GetAssociatedRigidBodies(Owner);
		const bool bAnyDynamic = Bodies.ContainsByPredicate([](const FVerseRigidBody* Body) { return Body->GetIsDynamic(); });
		const bool bAnyPending = Bodies.ContainsByPredicate([](const FVerseRigidBody* Body) { return Body->IsPhysicsBodyPendingInMass(); });
		if (!bAnyDynamic || !bAnyPending)
		{
			return false;
		}
		Owner->QueuePendingMotionWrite(MoveTemp(Write));
		return true;
	}

	bool has_dynamics_impl::IsSupportedForNetworking() const
	{
		return true;
	}

	bool has_dynamics_impl::GetDynamicImpl() const
	{
		if (!IsInitialized())
		{
			return IsDynamicInternal.Get();
		}

		// The aggregate body is only dynamic if every body is dynamic
		return AreAllBodiesDynamic(GetAssociatedRigidBodies(Owner));
	}

	void has_dynamics_impl::SetDynamicImpl(bool In)
	{
#if WITH_SERVER_CODE
		// We're on the server, if we've manually set the value we should know to take
		// this value when initializing.
		bIsDynamic_ValueSet = true;
#endif
	
		// Set the replicated value for is dynamic
		IsDynamicInternal.Set(In, this);

		ApplyIsDynamicToBodies();

		// Not initialized yet. With server code, OnInitializedInternal applies the stored value (bIsDynamic_ValueSet).
		if (!IsInitialized())
		{
			return;
		}

		// Notify the mesh_component of potential dynamicness change to allow ticking to start/stop.
		mesh_component* MeshComponent = Owner->Owner;
		MeshComponent->UpdateIsDynamic(In);

		// Gather the first frame of replicated movement. Otherwise, it'll be deferred one frame when
		// physics_replication_component::Tick next runs
		// By this point, we should have a physics_replication_component from UpdateIsDynamic
		if (IsValid(MeshComponent->Entity))
		{
			if (TObjectPtr<verse::physics_replication_component> RepComp =
				MeshComponent->Entity->GetComponentByType<physics_replication_component>())
			{
				RepComp->GatherCurrentMovement();
			}
		}
	}

	void has_dynamics_impl::OnRep_IsDynamicInternal()
	{
#if WITH_CLIENT_CODE
		// Only the replication system reaches this, so reaching it at all means the server's value is
		// now authoritative for us.
		bIsDynamic_ValueSet = true;
		ApplyIsDynamicToBodies();
#endif
	}

	void has_dynamics_impl::ApplyIsDynamicToBodies()
	{
		if (!IsInitialized())
		{
			return;
		}

		for (const FMeshPartPhysicsAssociation::FPerBodyAccessor PerRigidBody :
			FMeshPartPhysicsAssociation::GetBodies(Owner))
		{
			if (!PerRigidBody.bBodyAssociated)
			{
				continue;
			}

			if (FVerseRigidBody* Body = PerRigidBody.RigidBody)
			{
				Body->SetIsDynamic(IsDynamicInternal.Get());
			}
		}
	}

	void has_dynamics_impl::ApplyLinearImpulseImpl(::FVVector3 const& LinearImpulse)
	{
		if (!PhysicsInputValidation::ValidateFinite(
			Owner, TEXT("ApplyLinearImpulse"), TEXT("LinearImpulse"), LinearImpulse))
		{
			return;
		}

		if (QueuePendingMotionWrite([this, LinearImpulse]() { ApplyLinearImpulseImpl(LinearImpulse); }))
		{
			return;
		}

		// There's no FUnitConversion for N*s to kg*cm/s, but m to cm is equivalent (*100)
		// N*s = (kg*m/s^2)*s = kg*m/s. *100 to become kg*cm/s
		const FVector EngineLinearImpulse = VerseSpatialMath::ToFVector(LinearImpulse)
			* FUnitConversion::Convert(1.0f, EUnit::Meters, EUnit::Centimeters);
		if (!PhysicsInputValidation::ValidateCalculatedFinite(
			Owner, TEXT("ApplyLinearImpulse"), EngineLinearImpulse))
		{
			return;
		}

		// Kinematic bodies are skipped. The body instance would ignore an impulse on them, but the check is clearer.
		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);
		if (Bodies.Num() == 1)
		{
			if (Bodies[0]->GetIsDynamic())
			{
				Bodies[0]->AddLinearImpulse(EngineLinearImpulse);
			}
			return;
		}

		FBodyGroup Group;
		if (!GatherValidatedBodyGroup(
			Owner, TEXT("ApplyLinearImpulse"), Bodies, ERequiredGroupState::Linear, Group))
		{
			return;
		}

		FPerBodyValues Impulses;
		Impulses.SetNum(Bodies.Num());
		BodyGroupDynamics::DistributeLinear(Group.BodyStates, Group.State, EngineLinearImpulse, Impulses);
		if (!ValidateCalculatedPerBodyValues(Owner, TEXT("ApplyLinearImpulse"), Impulses))
		{
			return;
		}
		// Kinematic bodies are part of the calculation, but are skipped
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			if (Bodies[BodyIndex]->GetIsDynamic())
			{
				Bodies[BodyIndex]->AddLinearImpulse(Impulses[BodyIndex].Linear);
			}
		}
	}

	void has_dynamics_impl::ApplyAngularImpulseImpl(::FVVector3 const& AngularImpulse)
	{
		if (!PhysicsInputValidation::ValidateFinite(
			Owner, TEXT("ApplyAngularImpulse"), TEXT("AngularImpulse"), AngularImpulse))
		{
			return;
		}

		if (QueuePendingMotionWrite([this, AngularImpulse]() { ApplyAngularImpulseImpl(AngularImpulse); }))
		{
			return;
		}

		// There's no FUnitConversion for N*m*s to kg*cm^2/s, but N*m to kg*cm^2/s^2 is equivalent (*10000)
		// N*m*s = (kg*m/s^2) * m * s = kg*m^2/s. *10000 to become kg*cm^2/s
		const FVector EngineAngularImpulse = VerseSpatialMath::ToAxisFVector(AngularImpulse)
			* FUnitConversion::Convert(1.0f, EUnit::NewtonMeters, EUnit::KilogramCentimetersSquaredPerSecondSquared);
		if (!PhysicsInputValidation::ValidateCalculatedFinite(
			Owner, TEXT("ApplyAngularImpulse"), EngineAngularImpulse))
		{
			return;
		}

		// Kinematic bodies are skipped. The body instance would ignore an impulse on them, but the check is clearer.
		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);
		if (Bodies.Num() == 1)
		{
			if (Bodies[0]->GetIsDynamic())
			{
				Bodies[0]->AddAngularImpulse(EngineAngularImpulse);
			}
			return;
		}

		FBodyGroup Group;
		if (!GatherValidatedBodyGroup(
			Owner, TEXT("ApplyAngularImpulse"), Bodies, ERequiredGroupState::LinearAndAngular, Group))
		{
			return;
		}

		FPerBodyValues Impulses;
		Impulses.SetNum(Bodies.Num());
		BodyGroupDynamics::DistributeAngular(Group.BodyStates, Group.State, EngineAngularImpulse, Impulses);
		if (!ValidateCalculatedPerBodyValues(Owner, TEXT("ApplyAngularImpulse"), Impulses))
		{
			return;
		}
		// Kinematic bodies are part of the calculation, but are skipped
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			if (Bodies[BodyIndex]->GetIsDynamic())
			{
				Bodies[BodyIndex]->AddLinearImpulse(Impulses[BodyIndex].Linear);
				Bodies[BodyIndex]->AddAngularImpulse(Impulses[BodyIndex].Angular);
			}
		}
	}

	void has_dynamics_impl::GetLinearVelocityImpl(::FVVector3& Out) const
	{
		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);

		// With no bodies, the velocity stays unset. An unset value is used instead of an FVector that contains NaN,
		// because the NaN diagnostic in FVector reports that as an error.
		TOptional<FVector> Velocity;
		if (Bodies.Num() == 1)
		{
			Velocity = Bodies[0]->GetLinearVelocity();
		}
		else if (Bodies.Num() > 1)
		{
			FBodyGroup Group;
			GatherBodyGroup(Bodies, ERequiredGroupState::Linear, Group);
			if (Group.State.bHasValidMass)
			{
				Velocity = Group.State.LinearVelocity;
			}
		}

		if (!Velocity.IsSet() || !IsFiniteVector(Velocity.GetValue()))
		{
			Out = MakeGetterFailureVector();
			return;
		}

		Out = VerseSpatialMath::FromFVector(Velocity.GetValue()
			* FUnitConversion::Convert(1.0f, EUnit::CentimetersPerSecond, EUnit::MetersPerSecond));
	}

	void has_dynamics_impl::SetLinearVelocityImpl(::FVVector3 const& LinearVelocity)
	{
		if (!PhysicsInputValidation::ValidateFinite(
			Owner, TEXT("SetLinearVelocity"), TEXT("LinearVelocity"), LinearVelocity))
		{
			return;
		}

		if (QueuePendingMotionWrite([this, LinearVelocity]() { SetLinearVelocityImpl(LinearVelocity); }))
		{
			return;
		}

		const FVector EngineLinearVelocity = VerseSpatialMath::ToFVector(LinearVelocity)
			* FUnitConversion::Convert(1.0f, EUnit::MetersPerSecond, EUnit::CentimetersPerSecond);
		if (!PhysicsInputValidation::ValidateCalculatedFinite(
			Owner, TEXT("SetLinearVelocity"), EngineLinearVelocity))
		{
			return;
		}

		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);
		if (Bodies.Num() == 1)
		{
			if (Bodies[0]->GetIsDynamic())
			{
				Bodies[0]->SetLinearVelocity(EngineLinearVelocity);
			}
			return;
		}

		FBodyGroup Group;
		if (!GatherValidatedBodyGroup(
			Owner, TEXT("SetLinearVelocity"), Bodies, ERequiredGroupState::Linear, Group))
		{
			return;
		}

		// Calculate the velocity changes, then add them to the current velocities. Only the linear velocities change.
		FPerBodyValues NewVelocities;
		NewVelocities.SetNum(Bodies.Num());
		BodyGroupDynamics::CalculateSetLinearVelocity(
			Group.BodyStates, Group.State, EngineLinearVelocity, NewVelocities);
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			NewVelocities[BodyIndex].Linear += Group.BodyStates[BodyIndex].LinearVelocity;
		}
		if (!ValidateCalculatedPerBodyValues(Owner, TEXT("SetLinearVelocity"), NewVelocities))
		{
			return;
		}
		// Kinematic bodies are part of the calculation, but keep their own velocity
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			if (Bodies[BodyIndex]->GetIsDynamic())
			{
				Bodies[BodyIndex]->SetLinearVelocity(NewVelocities[BodyIndex].Linear);
			}
		}
	}

	void has_dynamics_impl::GetAngularVelocityImpl(::FVVector3& Out) const
	{
		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);

		// With no bodies, the angular velocity stays unset. An unset value is used instead of an FVector that contains
		// NaN, because the NaN diagnostic in FVector reports that as an error.
		TOptional<FVector> AngularVelocity;
		if (Bodies.Num() == 1)
		{
			AngularVelocity = Bodies[0]->GetAngularVelocity();
		}
		else if (Bodies.Num() > 1)
		{
			FBodyGroup Group;
			GatherBodyGroup(Bodies, ERequiredGroupState::LinearAndAngular, Group);
			if (Group.State.bHasValidInertia)
			{
				AngularVelocity = Group.State.AngularVelocity;
			}
		}

		if (!AngularVelocity.IsSet() || !IsFiniteVector(AngularVelocity.GetValue()))
		{
			Out = MakeGetterFailureVector();
			return;
		}

		Out = VerseSpatialMath::FromAxisFVector(AngularVelocity.GetValue());
	}

	void has_dynamics_impl::SetAngularVelocityImpl(::FVVector3 const& AngularVelocity)
	{
		if (!PhysicsInputValidation::ValidateFinite(
			Owner, TEXT("SetAngularVelocity"), TEXT("AngularVelocity"), AngularVelocity))
		{
			return;
		}

		if (QueuePendingMotionWrite([this, AngularVelocity]() { SetAngularVelocityImpl(AngularVelocity); }))
		{
			return;
		}

		// The conversion to engine units only reorders and negates components, so it cannot make a value non-finite.
		// The input check above is enough for the single body case.
		const FVector EngineAngularVelocity = VerseSpatialMath::ToAxisFVector(AngularVelocity);

		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);
		if (Bodies.Num() == 1)
		{
			if (Bodies[0]->GetIsDynamic())
			{
				Bodies[0]->SetAngularVelocity(EngineAngularVelocity);
			}
			return;
		}

		FBodyGroup Group;
		if (!GatherValidatedBodyGroup(
			Owner, TEXT("SetAngularVelocity"), Bodies, ERequiredGroupState::LinearAndAngular, Group))
		{
			return;
		}

		// Calculate the velocity changes, then add them to the current velocities
		FPerBodyValues NewVelocities;
		NewVelocities.SetNum(Bodies.Num());
		BodyGroupDynamics::CalculateSetAngularVelocity(
			Group.BodyStates, Group.State, EngineAngularVelocity, NewVelocities);
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			const BodyGroupDynamics::FBodyState& BodyState = Group.BodyStates[BodyIndex];
			NewVelocities[BodyIndex].Linear += BodyState.LinearVelocity;
			NewVelocities[BodyIndex].Angular += BodyState.AngularVelocity;
		}
		if (!ValidateCalculatedPerBodyValues(Owner, TEXT("SetAngularVelocity"), NewVelocities))
		{
			return;
		}
		// Kinematic bodies are part of the calculation, but keep their own velocities
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			if (Bodies[BodyIndex]->GetIsDynamic())
			{
				Bodies[BodyIndex]->SetLinearVelocity(NewVelocities[BodyIndex].Linear);
				Bodies[BodyIndex]->SetAngularVelocity(NewVelocities[BodyIndex].Angular);
			}
		}
	}

	void has_dynamics_impl::ApplyForceImpl(::FVVector3 const& Force)
	{
		if (!PhysicsInputValidation::ValidateFinite(Owner, TEXT("ApplyForce"), TEXT("Force"), Force))
		{
			return;
		}

		if (QueuePendingMotionWrite([this, Force]() { ApplyForceImpl(Force); }))
		{
			return;
		}

		const FVector EngineForce = VerseSpatialMath::ToFVector(Force)
			* FUnitConversion::Convert(1.0f, EUnit::Newtons, EUnit::KilogramCentimetersPerSecondSquared);
		if (!PhysicsInputValidation::ValidateCalculatedFinite(Owner, TEXT("ApplyForce"), EngineForce))
		{
			return;
		}

		// Kinematic bodies are skipped. The body instance would ignore a force on them, but the check is clearer.
		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);
		if (Bodies.Num() == 1)
		{
			if (Bodies[0]->GetIsDynamic())
			{
				Bodies[0]->GetBodyInstance().AddForce(EngineForce);
			}
			return;
		}

		FBodyGroup Group;
		if (!GatherValidatedBodyGroup(
			Owner, TEXT("ApplyForce"), Bodies, ERequiredGroupState::Linear, Group))
		{
			return;
		}

		FPerBodyValues Forces;
		Forces.SetNum(Bodies.Num());
		BodyGroupDynamics::DistributeLinear(Group.BodyStates, Group.State, EngineForce, Forces);
		if (!ValidateCalculatedPerBodyValues(Owner, TEXT("ApplyForce"), Forces))
		{
			return;
		}
		// Kinematic bodies are part of the calculation, but are skipped
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			if (Bodies[BodyIndex]->GetIsDynamic())
			{
				Bodies[BodyIndex]->GetBodyInstance().AddForce(Forces[BodyIndex].Linear);
			}
		}
	}

	void has_dynamics_impl::ApplyTorqueImpl(::FVVector3 const& Torque)
	{
		if (!PhysicsInputValidation::ValidateFinite(Owner, TEXT("ApplyTorque"), TEXT("Torque"), Torque))
		{
			return;
		}

		if (QueuePendingMotionWrite([this, Torque]() { ApplyTorqueImpl(Torque); }))
		{
			return;
		}

		const FVector EngineTorque = VerseSpatialMath::ToAxisFVector(Torque)
			* FUnitConversion::Convert(1.0f, EUnit::NewtonMeters, EUnit::KilogramCentimetersSquaredPerSecondSquared);
		if (!PhysicsInputValidation::ValidateCalculatedFinite(Owner, TEXT("ApplyTorque"), EngineTorque))
		{
			return;
		}

		// Kinematic bodies are skipped. The body instance would ignore a torque on them, but the check is clearer.
		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);
		if (Bodies.Num() == 1)
		{
			if (Bodies[0]->GetIsDynamic())
			{
				Bodies[0]->GetBodyInstance().AddTorqueInRadians(EngineTorque);
			}
			return;
		}

		FBodyGroup Group;
		if (!GatherValidatedBodyGroup(
			Owner, TEXT("ApplyTorque"), Bodies, ERequiredGroupState::LinearAndAngular, Group))
		{
			return;
		}

		// Each body gets a force and a torque
		FPerBodyValues ForcesAndTorques;
		ForcesAndTorques.SetNum(Bodies.Num());
		BodyGroupDynamics::DistributeAngular(Group.BodyStates, Group.State, EngineTorque, ForcesAndTorques);
		if (!ValidateCalculatedPerBodyValues(Owner, TEXT("ApplyTorque"), ForcesAndTorques))
		{
			return;
		}
		// Kinematic bodies are part of the calculation, but are skipped
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			if (Bodies[BodyIndex]->GetIsDynamic())
			{
				FBodyInstance& BodyInstance = Bodies[BodyIndex]->GetBodyInstance();
				BodyInstance.AddForce(ForcesAndTorques[BodyIndex].Linear);
				BodyInstance.AddTorqueInRadians(ForcesAndTorques[BodyIndex].Angular);
			}
		}
	}

	void has_dynamics_impl::ApplyLinearImpulseAtPositionImpl(
		::FVVector3 const& LinearImpulse, ::FVVector3 const& Position)
	{
		if (!PhysicsInputValidation::ValidateFinite(
				Owner, TEXT("ApplyLinearImpulseAtPosition"), TEXT("LinearImpulse"), LinearImpulse)
			|| !PhysicsInputValidation::ValidateFinite(
				Owner, TEXT("ApplyLinearImpulseAtPosition"), TEXT("Position"), Position))
		{
			return;
		}

		if (QueuePendingMotionWrite([this, LinearImpulse, Position]() { ApplyLinearImpulseAtPositionImpl(LinearImpulse, Position); }))
		{
			return;
		}

		// There's no FUnitConversion for N*s to kg*cm/s, but m to cm is equivalent (*100)
		// N*s = (kg*m/s^2)*s = kg*m/s. *100 to become kg*cm/s
		const FVector EngineLinearImpulse = VerseSpatialMath::ToFVector(LinearImpulse)
			* FUnitConversion::Convert(1.0f, EUnit::Meters, EUnit::Centimeters);
		if (!PhysicsInputValidation::ValidateCalculatedFinite(
			Owner, TEXT("ApplyLinearImpulseAtPosition"), EngineLinearImpulse))
		{
			return;
		}

		// Position is already in centimeters. The conversion only reorders and negates components, so it cannot make a
		// value non-finite, and the input check above is enough.
		const FVector EnginePosition = VerseSpatialMath::ToFVector(Position);

		// Kinematic bodies are skipped. The body instance would ignore an impulse on them, but the check is clearer.
		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);
		if (Bodies.Num() == 1)
		{
			if (Bodies[0]->GetIsDynamic())
			{
				Bodies[0]->GetBodyInstance().AddImpulseAtPosition(EngineLinearImpulse, EnginePosition);
			}
			return;
		}

		FBodyGroup Group;
		if (!GatherValidatedBodyGroup(
			Owner, TEXT("ApplyLinearImpulseAtPosition"), Bodies, ERequiredGroupState::LinearAndAngular, Group))
		{
			return;
		}

		// Each body gets a linear and an angular impulse
		FPerBodyValues Impulses;
		Impulses.SetNum(Bodies.Num());
		BodyGroupDynamics::DistributeLinearAtPosition(
			Group.BodyStates, Group.State, EngineLinearImpulse, EnginePosition, Impulses);
		if (!ValidateCalculatedPerBodyValues(Owner, TEXT("ApplyLinearImpulseAtPosition"), Impulses))
		{
			return;
		}
		// Kinematic bodies are part of the calculation, but are skipped
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			if (Bodies[BodyIndex]->GetIsDynamic())
			{
				Bodies[BodyIndex]->AddLinearImpulse(Impulses[BodyIndex].Linear);
				Bodies[BodyIndex]->AddAngularImpulse(Impulses[BodyIndex].Angular);
			}
		}
	}

	void has_dynamics_impl::ApplyForceAtPositionImpl(::FVVector3 const& Force, ::FVVector3 const& Position)
	{
		if (!PhysicsInputValidation::ValidateFinite(Owner, TEXT("ApplyForceAtPosition"), TEXT("Force"), Force)
			|| !PhysicsInputValidation::ValidateFinite(
				Owner, TEXT("ApplyForceAtPosition"), TEXT("Position"), Position))
		{
			return;
		}

		if (QueuePendingMotionWrite([this, Force, Position]() { ApplyForceAtPositionImpl(Force, Position); }))
		{
			return;
		}

		const FVector EngineForce = VerseSpatialMath::ToFVector(Force)
			* FUnitConversion::Convert(1.0f, EUnit::Newtons, EUnit::KilogramCentimetersPerSecondSquared);
		if (!PhysicsInputValidation::ValidateCalculatedFinite(Owner, TEXT("ApplyForceAtPosition"), EngineForce))
		{
			return;
		}

		// Position is already in centimeters. The conversion only reorders and negates components, so it cannot make a
		// value non-finite, and the input check above is enough.
		const FVector EnginePosition = VerseSpatialMath::ToFVector(Position);

		// Kinematic bodies are skipped. The body instance would ignore a force on them, but the check is clearer.
		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);
		if (Bodies.Num() == 1)
		{
			if (Bodies[0]->GetIsDynamic())
			{
				Bodies[0]->GetBodyInstance().AddForceAtPosition(EngineForce, EnginePosition);
			}
			return;
		}

		FBodyGroup Group;
		if (!GatherValidatedBodyGroup(
			Owner, TEXT("ApplyForceAtPosition"), Bodies, ERequiredGroupState::LinearAndAngular, Group))
		{
			return;
		}

		// Each body gets a force and a torque
		FPerBodyValues ForcesAndTorques;
		ForcesAndTorques.SetNum(Bodies.Num());
		BodyGroupDynamics::DistributeLinearAtPosition(
			Group.BodyStates, Group.State, EngineForce, EnginePosition, ForcesAndTorques);
		if (!ValidateCalculatedPerBodyValues(Owner, TEXT("ApplyForceAtPosition"), ForcesAndTorques))
		{
			return;
		}
		// Kinematic bodies are part of the calculation, but are skipped
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			if (Bodies[BodyIndex]->GetIsDynamic())
			{
				FBodyInstance& BodyInstance = Bodies[BodyIndex]->GetBodyInstance();
				BodyInstance.AddForce(ForcesAndTorques[BodyIndex].Linear);
				BodyInstance.AddTorqueInRadians(ForcesAndTorques[BodyIndex].Angular);
			}
		}
	}

	void has_dynamics_impl::GetVelocityAtPositionImpl(::FVVector3 const& Position, ::FVVector3& Out) const
	{
		// Check Position before it is converted to an FVector, because the NaN diagnostic in FVector reports NaN as an
		// error. Getters do not report invalid input.
		if (!IsFiniteVector(Position))
		{
			Out = MakeGetterFailureVector();
			return;
		}
		const FVector EnginePosition = VerseSpatialMath::ToFVector(Position);

		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);

		// With no bodies, the velocity stays unset. An unset value is used instead of an FVector that contains NaN,
		// because the NaN diagnostic in FVector reports that as an error.
		TOptional<FVector> Velocity;
		if (Bodies.Num() == 1)
		{
			Velocity = Bodies[0]->GetBodyInstance().GetUnrealWorldVelocityAtPoint(EnginePosition);
		}
		else if (Bodies.Num() > 1)
		{
			FBodyGroup Group;
			GatherBodyGroup(Bodies, ERequiredGroupState::LinearAndAngular, Group);
			if (Group.State.bHasValidInertia)
			{
				Velocity = BodyGroupDynamics::CalculateVelocityAtPosition(Group.State, EnginePosition);
			}
		}

		if (!Velocity.IsSet() || !IsFiniteVector(Velocity.GetValue()))
		{
			Out = MakeGetterFailureVector();
			return;
		}

		Out = VerseSpatialMath::FromFVector(Velocity.GetValue()
			* FUnitConversion::Convert(1.0f, EUnit::CentimetersPerSecond, EUnit::MetersPerSecond));
	}

	double has_dynamics_impl::GetMassImpl() const
	{
		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);
		if (Bodies.IsEmpty())
		{
			return GetterFailureValue;
		}

		double TotalMass = 0.0;
		for (const FVerseRigidBody* Body : Bodies)
		{
			TotalMass += Body->GetMassInKg();
		}

		if (!FMath::IsFinite(TotalMass))
		{
			return GetterFailureValue;
		}
		return TotalMass;
	}

	double has_dynamics_impl::GetMaxLinearVelocityImpl() const
	{
		const FAssociatedBodies Bodies = GetAssociatedRigidBodies(Owner);
		if (Bodies.IsEmpty())
		{
			return GetterFailureValue;
		}

		// The limit applies to each body, so the limit of the mesh part is the smallest one
		float SmallestLimit = TNumericLimits<float>::Max();
		for (const FVerseRigidBody* Body : Bodies)
		{
			SmallestLimit = FMath::Min(SmallestLimit, Body->GetBodyInstance().GetMaxLinearVelocity());
		}
		return ConvertSpeedLimitToVerse(
			SmallestLimit, FUnitConversion::Convert(1.0f, EUnit::CentimetersPerSecond, EUnit::MetersPerSecond));
	}

	void has_dynamics_impl::SetMaxLinearVelocityImpl(double MaxLinearVelocity)
	{
		float EngineLimit = 0.0f;
		if (!ConvertSpeedLimit(Owner, TEXT("SetMaxLinearVelocity"), TEXT("MaxLinearVelocity"), MaxLinearVelocity,
			FUnitConversion::Convert(1.0f, EUnit::MetersPerSecond, EUnit::CentimetersPerSecond), EngineLimit))
		{
			return;
		}

		// The limit is set on kinematic bodies too, so that it is in place if they become dynamic
		for (FVerseRigidBody* Body : GetAssociatedRigidBodies(Owner))
		{
			Body->GetBodyInstance().SetMaxLinearVelocity(EngineLimit);
		}
	}

	double has_dynamics_impl::GetMaxAngularVelocityImpl() const
	{
		const FAssociatedBodies Bodies = GetAssociatedRigidBodies(Owner);
		if (Bodies.IsEmpty())
		{
			return GetterFailureValue;
		}

		// The limit applies to each body, so the limit of the mesh part is the smallest one
		float SmallestLimit = TNumericLimits<float>::Max();
		for (const FVerseRigidBody* Body : Bodies)
		{
			SmallestLimit = FMath::Min(SmallestLimit, Body->GetBodyInstance().GetMaxAngularVelocityInRadians());
		}
		// Radians per second in both Verse and the engine
		return ConvertSpeedLimitToVerse(SmallestLimit, 1.0);
	}

	void has_dynamics_impl::SetMaxAngularVelocityImpl(double MaxAngularVelocity)
	{
		// Radians per second in both Verse and the engine
		float EngineLimit = 0.0f;
		if (!ConvertSpeedLimit(Owner, TEXT("SetMaxAngularVelocity"), TEXT("MaxAngularVelocity"),
			MaxAngularVelocity, 1.0, EngineLimit))
		{
			return;
		}

		// The limit is set on kinematic bodies too, so that it is in place if they become dynamic
		for (FVerseRigidBody* Body : GetAssociatedRigidBodies(Owner))
		{
			Body->GetBodyInstance().SetMaxAngularVelocityInRadians(EngineLimit, false);
		}
	}

	void has_dynamics_impl::GetCenterOfMassPositionImpl(::FVVector3& Out) const
	{
		const FAssociatedBodies Bodies = GetRigidBodiesWithPhysicsBody(Owner);

		// With no bodies, the position stays unset. An unset value is used instead of an FVector that contains NaN,
		// because the NaN diagnostic in FVector reports that as an error.
		TOptional<FVector> CenterOfMass;
		if (Bodies.Num() == 1)
		{
			CenterOfMass = Bodies[0]->GetGlobalMassTranslation();
		}
		else if (Bodies.Num() > 1)
		{
			FBodyGroup Group;
			GatherBodyGroup(Bodies, ERequiredGroupState::Linear, Group);
			if (Group.State.bHasValidMass)
			{
				CenterOfMass = Group.State.CenterOfMass;
			}
		}

		if (!CenterOfMass.IsSet() || !IsFiniteVector(CenterOfMass.GetValue()))
		{
			Out = MakeGetterFailureVector();
			return;
		}

		// Positions are in centimeters in both Verse and the engine
		Out = VerseSpatialMath::FromFVector(CenterOfMass.GetValue());
	}
}
