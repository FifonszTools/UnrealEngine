// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Math/Vector.h"
#include "UObject/WeakObjectPtr.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Components/PrimitiveComponent.h"
#include "GameFramework/Actor.h"
#include "GameFramework/MovementComponent.h"
#include "GameFramework/Pawn.h"

/** ICadenceStateSource over an actor whose root does not simulate: the transform is round-tripped straight off the AActor on the game thread. Velocity is deliberately not cached or restored - there is no dependable per-actor velocity to read (AActor::GetVelocity is virtual and unreliable), so a simulation that integrates velocity cannot be rewound through this source today. */
class FCadenceActorStateSource : public ICadenceStateSource
{
public:
	explicit FCadenceActorStateSource(AActor* InActor)
		: Actor(InActor)
	{
	}

	virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
	{
		const AActor* TrackedActor = Actor.Get();
		if (TrackedActor == nullptr)
		{
			return false;
		}
		OutState.X = TrackedActor->GetActorLocation();
		OutState.R = TrackedActor->GetActorQuat();
		/** Velocity not part of this source's state yet. */
		OutState.V = FVector::ZeroVector;
		OutState.W = FVector::ZeroVector;
		OutState.bSleeping = false;
		return true;
	}

	virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
	{
		AActor* TrackedActor = Actor.Get();
		USceneComponent* Root = TrackedActor ? TrackedActor->GetRootComponent() : nullptr;
		if (Root == nullptr)
		{
			return false;
		}

		/** Bypasses MoveComponent so a restore generates no overlaps (even an unswept move ends in UpdateOverlaps); children follow, and every owned body is teleported explicitly. */
		Root->SetWorldLocationAndRotationNoPhysics(State.X, State.R.Rotator());
		ForEachOwnedBody([](UPrimitiveComponent* Primitive, FBodyInstance& Body)
		{
			Body.SetBodyTransform(Primitive->GetComponentTransform(), ETeleportType::TeleportPhysics);
		});
		return true;
	}

	virtual bool IsValid_GameThread() const override
	{
		return Actor.IsValid();
	}

	/** Transform only (DECLARED not assumed): thresholding zero V/W avoids false-positive resims; sources with velocity opt in. */
	virtual ECadenceStateFields GetComparedFields() const override
	{
		return ECadenceStateFields::TransformOnly;
	}

	/** World transforms are cached, so an attached root would be restored against a parent it is not rewound with. */
	virtual bool IsAttached_GameThread() const override
	{
		const AActor* TrackedActor = Actor.Get();
		const USceneComponent* Root = TrackedActor ? TrackedActor->GetRootComponent() : nullptr;
		return Root != nullptr && Root->GetAttachParent() != nullptr;
	}

	virtual int32 GetAttachmentDepth_GameThread() const override
	{
		int32 Depth = 0;
		for (const AActor* Current = Actor.Get(); Current != nullptr; )
		{
			const AActor* Parent = Current->GetAttachParentActor();
			/** Cycles are impossible through the attachment API, but a corrupt graph must not hang the rewind. */
			if (Parent == nullptr || Parent == Current || Depth > 64)
			{
				break;
			}
			++Depth;
			Current = Parent;
		}
		return Depth;
	}

	/** Movement components derive velocity from position changes; tell them the jump was a rewind. */
	virtual void OnRewound_GameThread() override
	{
		AActor* TrackedActor = Actor.Get();
		if (UMovementComponent* MovementComponent = TrackedActor ? TrackedActor->FindComponentByClass<UMovementComponent>() : nullptr)
		{
			MovementComponent->OnTeleported();
		}
	}

	virtual const APlayerState* GetDrivingPlayer_GameThread() const override
	{
		const APawn* Pawn = Cast<APawn>(Actor.Get());
		return Pawn ? Pawn->GetPlayerState() : nullptr;
	}

	/** Every primitive, not just the root: a root-only walk misses child bodies. Welded primitives share one body. */
	virtual void GetPhysicsBodies_GameThread(TArray<FBodyInstance*>& OutBodies) const override
	{
		ForEachOwnedBody([&OutBodies](UPrimitiveComponent* /*Primitive*/, FBodyInstance& Body) { OutBodies.AddUnique(&Body); });
	}

	virtual int32 PushPhysicsBodies_GameThread() override
	{
		int32 NumPushed = 0;
		ForEachOwnedBody([&NumPushed](UPrimitiveComponent* Primitive, FBodyInstance& Body)
		{
			/** ETeleportType::None: a kinematic body takes this as its kinematic target. */
			Body.SetBodyTransform(Primitive->GetComponentTransform(), ETeleportType::None);
			++NumPushed;
		});
		return NumPushed;
	}

	virtual void RefreshOverlaps_GameThread() override
	{
		AActor* TrackedActor = Actor.Get();
		if (USceneComponent* Root = TrackedActor ? TrackedActor->GetRootComponent() : nullptr)
		{
			Root->UpdateOverlaps();
		}
	}

	virtual FString GetDebugName() const override
	{
		return GetNameSafe(Actor.Get());
	}

private:
	/** Visits each valid game-thread-driven body once, paired with the primitive that owns it, so a welded child never pushes its own transform onto its parent's body; a simulating child belongs to the physics resim. */
	template <typename FuncType>
	void ForEachOwnedBody(FuncType&& Func) const
	{
		const AActor* TrackedActor = Actor.Get();
		if (TrackedActor == nullptr)
		{
			return;
		}

		TInlineComponentArray<UPrimitiveComponent*> Primitives(TrackedActor);
		for (UPrimitiveComponent* Primitive : Primitives)
		{
			/** Single-body components only: a skeletal mesh's bone bodies sit at bone x component transform, so pushing the component transform onto one would misplace it. */
			FBodyInstance* Body = Primitive ? Primitive->GetBodyInstance() : nullptr;
			if (Body != nullptr && Body->IsValidBodyInstance() && Body->OwnerComponent.Get() == Primitive && Body->InstanceBodyIndex == INDEX_NONE && !Primitive->IsSimulatingPhysics())
			{
				Func(Primitive, *Body);
			}
		}
	}

	TWeakObjectPtr<AActor> Actor;
};
