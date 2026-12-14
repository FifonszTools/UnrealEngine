// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Physics/PendingPhysicsBodyBinding.h"

#include "Containers/ContainerAllocationPolicies.h"
#include "MeshEntityComponent.h"
#include "MeshPart.h"
#include "MeshPartPhysicsAssociation.h"
#include "Physics/VerseRigidBody.h"

namespace verse
{
	FPendingPhysicsBodyBinding::~FPendingPhysicsBodyBinding()
	{
		Unbind();
	}

	TUniquePtr<FPendingPhysicsBodyBinding> FPendingPhysicsBodyBinding::Bind(UObject& InGuard, mesh_part& InOwner, TFunction<void()> InOnNoBodyPending, TFunction<void()> InOnPendingBodyLeft)
	{
		if (!FVerseRigidBody::MayDeferPhysicsBodyToMass(InOwner.Owner->GetEntity()))
		{
			return nullptr;
		}

		// FMeshPartPhysicsAssociation lists a body once per association, and the one body of a mesh component for every entry.
		TArray<FVerseRigidBody*, TInlineAllocator<4>> Bodies;
		for (const FMeshPartPhysicsAssociation::FPerBodyAccessor PerRigidBody : FMeshPartPhysicsAssociation::GetBodies(&InOwner))
		{
			if (PerRigidBody.RigidBody != nullptr)
			{
				Bodies.AddUnique(PerRigidBody.RigidBody);
			}
		}
		if (Bodies.IsEmpty())
		{
			return nullptr;
		}

		TUniquePtr<FPendingPhysicsBodyBinding> Binding(new FPendingPhysicsBodyBinding());
		for (FVerseRigidBody* Body : Bodies)
		{
			FBoundBody& BoundBody = Binding->BoundBodies.AddDefaulted_GetRef();
			BoundBody.Body = Body->AsWeak();
			BoundBody.Handle = Body->AddOnBodyEventCallback(FOnVerseRigidBodyEvent::FDelegate::CreateRaw(Binding.Get(), &FPendingPhysicsBodyBinding::OnBodyEvent));
		}
		Binding->Guard = &InGuard;
		Binding->OnNoBodyPending = MoveTemp(InOnNoBodyPending);
		Binding->OnPendingBodyLeft = MoveTemp(InOnPendingBodyLeft);
		return Binding;
	}

	bool FPendingPhysicsBodyBinding::IsAnyBodyPending() const
	{
		for (const FBoundBody& BoundBody : BoundBodies)
		{
			const TSharedPtr<FVerseRigidBody> Body = BoundBody.Body.Pin();
			if (Body.IsValid() && Body->IsPhysicsBodyPendingInMass())
			{
				return true;
			}
		}
		return false;
	}

	void FPendingPhysicsBodyBinding::Unbind()
	{
		for (const FBoundBody& BoundBody : BoundBodies)
		{
			if (const TSharedPtr<FVerseRigidBody> Body = BoundBody.Body.Pin())
			{
				Body->RemoveOnBodyEventCallback(BoundBody.Handle);
			}
		}
		BoundBodies.Empty();
		Guard.Reset();
		OnNoBodyPending = nullptr;
		OnPendingBodyLeft = nullptr;
	}

	void FPendingPhysicsBodyBinding::OnBodyEvent(FVerseRigidBody& RigidBody, EVerseRigidBodyEvent Event, Chaos::FPhysicsObject* PhysicsObject)
	{
		const bool bCancelled = Event == EVerseRigidBodyEvent::PendingBodyInstanceCancelled;
		if (!bCancelled && Event != EVerseRigidBodyEvent::BodyInstanceCreated && Event != EVerseRigidBodyEvent::BodyInstanceNotCreated)
		{
			return;
		}
		if (!Guard.IsValid())
		{
			return;
		}

		// The binding stays bound for the next time a body waits. Copies of what the callbacks need, as a callback may destroy
		// this binding; removing this delegate inside its own broadcast is supported.
		const TWeakObjectPtr<UObject> GuardCopy = Guard;
		TFunction<void()> PendingBodyLeftCallback;
		if (bCancelled)
		{
			PendingBodyLeftCallback = OnPendingBodyLeft;
		}
		// A cancelled body left the scene before it had shapes or a proxy to read the begin-simulation state from: that state
		// waits for the body the part gets next, as the writes do.
		TFunction<void()> NoBodyPendingCallback;
		if (!bCancelled && !IsAnyBodyPending())
		{
			NoBodyPendingCallback = OnNoBodyPending;
		}

		if (PendingBodyLeftCallback)
		{
			PendingBodyLeftCallback();
		}
		if (NoBodyPendingCallback && GuardCopy.IsValid())
		{
			NoBodyPendingCallback();
		}
	}
} // namespace verse
