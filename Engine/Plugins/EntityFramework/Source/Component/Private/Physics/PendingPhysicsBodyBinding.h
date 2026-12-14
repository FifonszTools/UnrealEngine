// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Delegates/IDelegateInstance.h"
#include "HAL/Platform.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/WeakObjectPtr.h"

class UObject;
enum class EVerseRigidBodyEvent : uint8;

namespace Chaos
{
	struct FPhysicsObject;
}

namespace verse
{
	class FVerseRigidBody;
	class mesh_part;

	/**
	 * Runs work each time no rigid body of a mesh part waits for Mass to create its physics body
	 * (SceneGraph.Mass.BodyInstancesInitialization.Enabled): Mass created it, could not, or the body left the scene first. A
	 * body waits again each time it returns to the scene, after the component is disabled and enabled for example, so an
	 * owner keeps the binding for the whole simulation. Begin-simulation state that reads the physics body waits this way, as
	 * Mass creates the body in a later phase of the same frame, and so do the writes made while a body waits.
	 */
	// BH-RULE: Each part binds its own callback and replays its own queue; a cancelled body's state waits for the next body or lapses with none.
	class FPendingPhysicsBodyBinding
	{
	public:
		/**
		 * Binds to every body of Owner, once per body. Null when Owner has no body, or where no body of Owner can wait for
		 * Mass (FVerseRigidBody::MayDeferPhysicsBodyToMass). Destroying the binding unbinds it.
		 * Both callbacks run on the game thread inside a broadcast of a bound body, only while Guard is still a valid object,
		 * and may destroy the binding. OnPendingBodyLeft runs inside PendingBodyInstanceCancelled. OnNoBodyPending runs inside
		 * BodyInstanceCreated or BodyInstanceNotCreated, each time that leaves no bound body waiting; a cancelled body leaves
		 * the state waiting for the body that comes next.
		 */
		[[nodiscard]] static TUniquePtr<FPendingPhysicsBodyBinding> Bind(UObject& Guard, mesh_part& Owner, TFunction<void()> OnNoBodyPending, TFunction<void()> OnPendingBodyLeft);

		/** True while a bound body waits for Mass. */
		bool IsAnyBodyPending() const;

		~FPendingPhysicsBodyBinding();
		FPendingPhysicsBodyBinding(const FPendingPhysicsBodyBinding&) = delete;
		FPendingPhysicsBodyBinding& operator=(const FPendingPhysicsBodyBinding&) = delete;

	private:
		FPendingPhysicsBodyBinding() = default;
		void Unbind();
		void OnBodyEvent(FVerseRigidBody& RigidBody, EVerseRigidBodyEvent Event, Chaos::FPhysicsObject* PhysicsObject);

		struct FBoundBody
		{
			TWeakPtr<FVerseRigidBody> Body;
			FDelegateHandle Handle;
		};
		TArray<FBoundBody> BoundBodies;
		TWeakObjectPtr<UObject> Guard;
		TFunction<void()> OnNoBodyPending;
		TFunction<void()> OnPendingBodyLeft;
	};
} // namespace verse
