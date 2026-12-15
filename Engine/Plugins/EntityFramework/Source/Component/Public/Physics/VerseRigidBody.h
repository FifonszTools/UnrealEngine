// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Component.h"
#include "PhysicsEngine/BodyInstance.h"
#include "Collision/CollisionChannel.h"
#include "Collision/CollisionQuery.h"
#include "Misc/Optional.h"
#include "RigidPhysicsCoreFwd.h"
#include "Physics/EntityComponentChaosData.h"
#include "Templates/SharedPointer.h"

#define UE_API COMPONENT_API

class UCollisionProfileAsset;
class UWorld;
class IPhysicsBodyInstanceOwner;
enum class EMassPhysicsBodyInstanceInitializationResult : uint8;

namespace Chaos
{
	class FShapeInstanceProxy;
	struct FCollisionEventData;
	enum class ESleepType : uint8;
}

namespace verse
{
	class FVerseRigidBody;
}

DECLARE_MULTICAST_DELEGATE_TwoParams(FOnVerseRigidBodyCollisionCallback, verse::FVerseRigidBody* /*RigidBody*/, const Chaos::FCollisionEventData& /*CollisionEventData*/);

/**
 * Events a FVerseRigidBody raises about itself. Naming rule: subject first, past tense for a change that has already
 * been applied (BodyInstanceCreated, IsDynamicChanged), present participle for something about to happen while the
 * old state is still readable (BodyInstanceDestroying).
 */
enum class EVerseRigidBodyEvent : uint8
{
	/** A body instance was created; PhysicsObject is the new handle. */
	BodyInstanceCreated,
	/** The body instance is about to be freed; PhysicsObject is still valid. Listeners that cached it must drop it now. */
	BodyInstanceDestroying,
	/** The dynamic flag changed; PhysicsObject is the current handle, null when there is no body instance. */
	IsDynamicChanged,
	/**
	 * The body instance a body waited for is not coming: Mass could not create it, and neither could the direct path.
	 * PhysicsObject is null. Raised on the Mass path only; a body that leaves the scene while it waits raises
	 * PendingBodyInstanceCancelled instead.
	 */
	BodyInstanceNotCreated,
	/**
	 * The body instance a body waited for is no longer wanted: the body left the scene before Mass created it. The body it
	 * gets when it returns starts from the entity transform, as a body made directly does. PhysicsObject is null. Raised on
	 * the Mass path only.
	 */
	PendingBodyInstanceCancelled,
};
DECLARE_MULTICAST_DELEGATE_ThreeParams(FOnVerseRigidBodyEvent, verse::FVerseRigidBody& /*RigidBody*/, EVerseRigidBodyEvent /*Event*/, Chaos::FPhysicsObject* /*PhysicsObject*/);

namespace verse
{
	class component;
	class entity;

	/**
	 * Whether an entity body must block FCC_Trace_Interaction regardless of its authored collision profile.
	 *
	 * This module cannot answer that itself - interactable_component lives in the EntityInteract
	 * game feature, which binds this on module startup. Unbound means no entity is interactable, so every
	 * body keeps the response its own profile authored.
	 *
	 * Keyed on the component, not on initialisation state, so it does not depend on interactable_component
	 * and the mesh's rigid body initialising in a particular order.
	 */
	DECLARE_DELEGATE_RetVal_OneParam(bool, FShouldEntityBlockInteractionTrace, const component& /*BodyOwner*/);
	COMPONENT_API FShouldEntityBlockInteractionTrace& GetShouldEntityBlockInteractionTraceDelegate();

	/** Whether a body collision mode includes the physics half. */
	UE_API bool ExtractIsCollidable(ECollisionEnabled::Type CollisionEnabled);

	/** Whether a body collision mode includes the query half. */
	UE_API bool ExtractIsQueryable(ECollisionEnabled::Type CollisionEnabled);

	/** Maps the mesh_component Collidable and Queryable flags onto the single ECollisionEnabled value a body carries. */
	UE_API ECollisionEnabled::Type MakeCollisionEnabled(bool bIsCollidable, bool bIsQueryable);
}

namespace verse
{
	class FVerseRigidBody : public TSharedFromThis<FVerseRigidBody>
	{
		friend class FVersePhysicsScene;

	public:
		UE_API void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);
		UE_API void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize);

		// TODO: should take verse collision_volumes, not body setup
		UE_API static FVerseRigidBodySharedPtr Make(TNotNull<component*> InOwner, TWeakObjectPtr<UBodySetup> BodySetup, IPhysicsBodyInstanceOwner* BodyInstanceOwner);

		UE_API ~FVerseRigidBody();

		// Whether the body is currently active in the simulation
		UE_API bool IsInScene() const;

		// Whether the physics body (the particle in the physics engine) exists. A body in the scene gets one when it
		// first needs physics: when it has collision or queries, or becomes dynamic. It then keeps it while it is in
		// the scene.
		UE_API bool HasPhysicsBody() const;

		// True while Mass has yet to create the physics body that InitBodyInstance deferred to it
		// (SceneGraph.Mass.BodyInstancesInitialization.Enabled). HasPhysicsBody is false meanwhile.
		UE_API bool IsPhysicsBodyPendingInMass() const;

		// True where InitBodyInstance defers a body of Entity to Mass: SceneGraph.Mass.BodyInstancesInitialization.Enabled is
		// set, the world of Entity hosts the Mass simulation, and physics state creation is not asynchronous. A body whose
		// transform Mass would reject, or that Mass could not create once, is still created directly.
		static UE_API bool MayDeferPhysicsBodyToMass(const entity* Entity);

		UE_API FVersePhysicsScene* GetPhysicsScene() const;

		// Move the body and reset physics at the new location
		UE_API void SetTransform(const FTransform3d& InTransform);

		// Move the body without changing any non-transform related state (e.g., velocity is unchanged)
		UE_API void UpdateTransform(const FTransform3d& InTransform);

		UE_API bool IsSleeping() const;

		UE_API bool GetIsDynamic() const;
		UE_API void SetIsDynamic(bool bInIsDynamic);

		// A sleep type set from content for this body, applied over the SceneGraph.Physics.DynamicPartsNeverSleep
		// default now and whenever the physics body is created. Sleep type is a per-body value, so the last caller
		// wins when several mesh parts share the body.
		UE_API void SetSleepTypeOverride(Chaos::ESleepType InSleepType);
		UE_API void SetIsCollidable(bool bInEnabled);
		UE_API void SetIsQueryable(bool bInEnabled);
		UE_API void SetIsStrictlyStatic(bool bInStrictlyStatic);
		UE_API void SetCollisionProfile(ECollisionChannel InChannel, const FCollisionResponseContainer& InResponses);

		/**
		 * Re-applies this body's interact-trace response from the current state of its entity.
		 *
		 * Whether the body blocks the interact trace is decided when the body is created, so an interactable component
		 * attached to the entity afterwards would leave the body ignoring the trace. Call this when that decision may
		 * have changed.
		 *
		 * Does nothing for a body that is not in a scene or has collision off: it has no physics body, and it gets the
		 * response when one is created.
		 */
		UE_API void RefreshInteractionTraceResponse();
		UE_API double GetMassInKg() const;
		UE_API void SetMassInKg(const double NewValue);
		UE_API FVector GetGlobalMassTranslation() const;
		UE_API void SetGlobalMassTranslation(const FVector NewValue);
		UE_API FVector GetLocalMassTranslation() const;
		UE_API void SetLocalMassTranslation(const FVector NewValue);
		UE_API FVector GetInertia() const;
		UE_API void SetInertia(const FVector NewValue);
		UE_API FQuat GetRotationOfMass() const;
		UE_API void SetRotationOfMass(const FQuat NewValue);
		UE_API FVector GetGlobalTranslation() const;
		UE_API void SetGlobalTranslation(const FVector NewValue);
		UE_API FQuat GetGlobalRotation() const;
		UE_API void SetGlobalRotation(const FQuat NewValue);
		UE_API FVector GetLinearVelocity() const;
		UE_API void SetLinearVelocity(const FVector NewValue);
		UE_API FVector GetAngularVelocity() const;
		UE_API void SetAngularVelocity(const FVector NewValue);
		UE_API void SetGravityGroupIndex(const int64 NewValue);
		UE_API void SetMaxAngularVelocityInRadians(const double NewValue);
		UE_API void AddLinearImpulse(const FVector& LinearImpulseVector);
		UE_API void AddAngularImpulse(const FVector& AngularImpulseVector);

		UE_API FPhysicsActorHandle GetPhysicsActor();
		UE_API const UBodySetup* GetBodySetup() const;

		FBodyInstance& GetBodyInstance()
		{
			checkf(SharedBodyInstance.IsValid(), TEXT("Should always be set at construction"));
			return *SharedBodyInstance.Get();
		}

		const FBodyInstance& GetBodyInstance() const
		{
			checkf(SharedBodyInstance.IsValid(), TEXT("Should always be set at construction"));
			return *SharedBodyInstance.Get();
		}

		UE_API ECollisionEnabled::Type GetCollisionEnabled() const;

		UE_API ECollisionChannel GetCollisionChannel() const;

		UE_API const FCollisionResponseContainer& GetCollisionResponseToChannels() const;

		// Whether this body's collision is allowed to contribute to navigation.
		bool GetCanAffectNavigation() const { return bCanAffectNavigation; }
		UE_API void SetCanAffectNavigation(bool bInCanAffectNavigation);

		UE_API void VisitOverlaps(const FTransform3d& InTransform, const FOverlapHitFunctorRef& OverlapVisitor);

		// Same as VisitOverlaps, but visits each entity
		UE_API void VisitEntityOverlaps(const FTransform3d& InTransform, const FEntityHitFunctorRef& EntityVisitor);

		component* GetOwner() const { return Owner; }

		UE_API TArray<Chaos::FPhysicsObject*> GetAllPhysicsObjects() const;

		// This body's physics object, or null if it has no valid body instance. Prefer this and
		// OwnsPhysicsObject to GetAllPhysicsObjects, which returns a TArray by value and so allocates
		// per call - both of these are on the per-hit scene query path.
		UE_API Chaos::FPhysicsObject* GetPhysicsObject() const;

		// True if InPhysicsObject belongs to this body.
		UE_API bool OwnsPhysicsObject(const Chaos::FPhysicsObject* InPhysicsObject) const;

		UE_API IPhysicsProxyBase* GetPhysicsProxy() const;

		UE_API void OnPostPhysicsTick();

		UE_API void OnCollision(const Chaos::FCollisionEventData& CollisionEventData);

		UE_API FDelegateHandle AddOnCollisionCallback(const TFunction<void(FVerseRigidBody* RigidBody, const Chaos::FCollisionEventData&)>& InOnCollisionCallback);

		/** Body instance lifetime and dynamic-flag changes, see EVerseRigidBodyEvent. Raised on the game thread outside the scene lock. */
		UE_API FDelegateHandle AddOnBodyEventCallback(const FOnVerseRigidBodyEvent::FDelegate& InDelegate);
		UE_API void RemoveOnBodyEventCallback(FDelegateHandle InHandle);

		// Called by collision-callback handlers that ended their dispatch with non-empty
		// prior-contact tracking state. Ensures the scene re-dispatches this body next frame
		// so the handler can emit exit events even if the body has no current-frame collisions.
		UE_API void NotifyHadContactThisFrame();

		UE_API void SetPhysicalMaterialOverride(UPhysicalMaterial* InPhysicalMaterialOverride);

	private:
		UE_API FVerseRigidBody(TNotNull<component*> InOwner, TWeakObjectPtr<UBodySetup> InBodySetup, IPhysicsBodyInstanceOwner* InBodyInstanceOwner);

		void AddToScene(FVersePhysicsScene* InPhysicsScene, const FTransform3d& InTransform);
		void RemoveFromScene();
		void UpdateBodyInstance();

		// Whether the body needs a physics body now: it is in the scene, and it has collision or queries, or is dynamic
		bool NeedsPhysicsBody() const;

		void InitBodyInstance();
		void TermBodyInstance();

		// Hears how the Mass batch initializer left the physics body InitBodyInstance deferred to it
		// (SceneGraph.Mass.BodyInstancesInitialization.Enabled). Game thread, outside the physics write lock.
		void OnMassBodyInstanceInitialized(FBodyInstance& InBodyInstance, EMassPhysicsBodyInstanceInitializationResult Result);

		// Registers the proxy, applies the sleep type and raises BodyInstanceCreated. Called once the physics body
		// exists, by InitBodyInstance or by Mass.
		void OnPhysicsBodyCreated();

		// Unregisters the proxy and raises BodyInstanceDestroying while the physics body still exists.
		void OnPhysicsBodyDestroying();

		// Writes SleepTypeOverride, or the SceneGraph.Physics.DynamicPartsNeverSleep default, to the physics body.
		// Called when the physics body is created and when the override changes.
		void ApplySleepType();

		TObjectPtr<component> Owner;
		FVersePhysicsScene* PhysicsScene;

		TSharedPtr<FBodyInstance> SharedBodyInstance;
		FTransform3d BodyTransform;
		TWeakObjectPtr<UBodySetup> BodySetup;
		IPhysicsBodyInstanceOwner* BodyInstanceOwner;
		TSharedPtr<FEntityComponentChaosData> ChaosUserData;

		FOnVerseRigidBodyCollisionCallback OnCollisionCallback;
		FOnVerseRigidBodyEvent OnBodyEvent;

		// Applies this body's FCC_Trace_Interaction response: ECR_Block if the entity is interactable,
		// otherwise AuthoredInteractionResponse.
		void ApplyInteractionTraceResponse();

		// The interaction-channel response the collision profile asked for, captured before we override it.
		ECollisionResponse AuthoredInteractionResponse = ECR_Ignore;

		TOptional<Chaos::ESleepType> SleepTypeOverride;

		bool bInPostPhysicsTick = false;
		bool bStrictlyStatic = false;
		// Set by InitBodyInstance when it defers the physics body to Mass. Cleared when Mass completes it, or when the
		// body leaves the scene first.
		bool bPhysicsBodyPendingInMass = false;
		// Set when Mass reported that it could not create the physics body. The direct path creates it then, and on every
		// later request, as it does for every body it cannot create. Cleared when the body leaves the scene.
		bool bMassCouldNotCreatePhysicsBody = false;
		// Set when SetInertia() writes an explicit inertia tensor to the live physics body; cleared when the body is torn down.
		bool bHasExplicitInertia = false;
		bool bCanAffectNavigation = true;
	};
}

#undef UE_API
