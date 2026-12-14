// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "Math/Transform.h"
#include "Misc/NotNull.h"
#include "Physics/MassPhysicsBodyInstanceOwnership.h"
#include "PhysicsInterfaceDeclaresCore.h"

class FChaosUserDefinedEntity;
class IPhysicsBodyInstanceOwner;
class UBodySetup;
class UPrimitiveComponent;
struct FBodyInstance;

#define UE_API MASSENGINE_API

namespace UE::MassEngine::Physics
{
	/** The bodies to initialize and how, for InitializeBodyInstances. Views only: the call is synchronous. */
	struct FBodyInstancesInitializationParams
	{
		/** The bodies. A null entry is skipped. */
		TConstArrayView<FBodyInstance*> Bodies;

		/** World space transform per body. */
		TConstArrayView<FTransform> Transforms;

		/** Empty, one entry shared by every body, or one entry per body. A stale ownership skips its body. */
		TConstArrayView<FMassPhysicsBodyInstanceOwnership> Ownerships;

		/** User data set on the created physics objects. Empty, one entry shared by every body (owners relying on InstanceBodyIndex), or one per body. */
		TConstArrayView<FChaosUserDefinedEntity*> UserDefinedEntities;

		/** Optional, one entry per body: how each body was left. */
		TArrayView<EMassPhysicsBodyInstanceInitializationResult> OutResults;

		/** Optional component given to the body initialization. */
		UPrimitiveComponent* PrimitiveComponent = nullptr;

		/** Owner of every body whose ownership names none. */
		IPhysicsBodyInstanceOwner* BodyInstanceOwner = nullptr;

		/** Whether the bodies are dynamic. Each body's bSimulatePhysics decides whether it simulates. */
		bool bDynamic = false;

		/** Whether each body's InstanceBodyIndex is set to its index in Bodies, for owners mapping hits back to instances. */
		bool bAssignInstanceBodyIndex = false;

		/** Whether a body that has a physics actor already is kept, with an ensure, instead of terminated and created again. */
		bool bKeepInitializedBodies = false;
	};

	/**
	 * Initializes the bodies in PhysScene from BodySetup in one batch; each body is stamped with its own owner and source object.
	 * Notifies no owner.
	 * Game thread, unless FPhysScene::SupportsAsyncPhysicsStateCreation() is true and every body meets what the init helper needs off
	 * it: BodySetup has its physics meshes (bCreatedPhysicsMeshes, or bNeverNeedsCookedCollisionData), the body cached its creation
	 * inputs (FBodyInstance::CachePhysicsCreationInputs; without them the shape filter and materials resolve UObjects off the game
	 * thread), a body that is initialized already is not registered for collision events (TermBody unregisters on the game thread
	 * only), and nothing writes to the body meanwhile. In editor builds the walkable slope override of BodySetup is read on the game
	 * thread only, as a designer may edit it meanwhile: a caller off it seeds each body's own first, as FastGeo does.
	 * @return The number of bodies that got a physics actor.
	 */
	// BH-RULE: Off the game thread the helper reads cached creation inputs only and nothing writes to the body meanwhile.
	// BH-RULE: Ownerships are re-checked on the game thread before any report; no caller combines a cached filter with a per-body source object.
	// BH-RULE: A body the helper took but left without a physics actor is reported NotCreated; the auto-weld early return needs a parented component.
	UE_API int32 InitializeBodyInstances(FPhysScene& PhysScene, TNotNull<UBodySetup*> BodySetup, const FBodyInstancesInitializationParams& Params);

	/** Clears the user data of the bodies' physics objects and terminates the bodies. Null and uninitialized bodies are skipped. */
	UE_API void TermBodyInstances(TConstArrayView<FBodyInstance*> Bodies);
}

#undef UE_API
