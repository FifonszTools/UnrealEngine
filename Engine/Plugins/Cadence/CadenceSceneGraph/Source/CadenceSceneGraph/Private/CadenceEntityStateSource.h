// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "CadenceCharacterMovementPredictor.h"
#include "Containers/Set.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/World.h"
#include "Entity.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "MeshEntityComponent.h"
#include "Misc/NotNull.h"
#include "Misc/Optional.h"
#include "Origin.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PossessableComponent.h"
#include "RigidBodyComponent.h"
#include "Templates/UniquePtr.h"
#include "TransformEntityComponent.h"
#include "UObject/ObjectKey.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtr.h"

class APlayerState;
class UCadencePredictsTickSubsystem;

namespace UE::CadenceSceneGraph
{
	/** The APlayerState of the player possessing Possessable's entity on this machine, or null when no player possesses it (or its player state has not replicated yet). */
	const APlayerState* ResolvePossessingPlayer(const verse::possessable_component* Possessable);

	/** The key a <predicts> handler on Object, or a <predicts> var of Object, is driven under: the entity Object is or is outered to, else Object itself, as for a creative_device or an instance of a plain Verse class. */
	UObject* GetDriverKey(UObject* Object);

	/** The players driving DriverKey (see GetDriverKey), appended to OutPlayers each once: those whose input_events its <predicts> handlers subscribe to (clients, as of the last gather) and the one possessing it through Possessable. */
	void ResolveDrivingPlayers(const UObject* DriverKey, const verse::possessable_component* Possessable, TArray<const APlayerState*>& OutPlayers);

	/**
	 * Offers the state cache the predicted state Owner stands for:
	 * for an entity, or any object outered to one, the entity's transform.
	 * The transform component is the correlation object, and one transform is offered once per gather (Offered).
	 * A body Chaos simulates is left to the physics resim.
	 * An object of neither kind yields nothing.
	 */
	void AddPredictedStateCandidate(UWorld& World, UObject* Owner, TSet<verse::transform_component*>& Offered, TArray<FCadenceTrackedCandidate>& OutCandidates);

	/**
	 * The object the state cache tracks Object by:
	 * the entity's transform component for an entity or any object outered to one, Object itself otherwise.
	 */
	UObject* ResolvePredictedStateOwner(UObject* Object);

	/** The body of Entity's own mesh_component, with OutMesh set to that component; null when the entity has no mesh, or its body is not in the scene. */
	inline FBodyInstance* FindEntityBodyInScene(const verse::entity* Entity, verse::mesh_component*& OutMesh)
	{
		OutMesh = Entity ? Entity->GetComponentByType<verse::mesh_component>() : nullptr;
		/** In scene before GetRigidBody, which ensures when the mesh has no body yet. */
		verse::rigid_body* RigidBody = (OutMesh != nullptr && OutMesh->IsInScene().IsSet()) ? OutMesh->GetRigidBody().Get() : nullptr;
		if (RigidBody == nullptr || !RigidBody->IsInScene())
		{
			return nullptr;
		}

		FBodyInstance* Body = static_cast<const IPhysicsBodyInstanceOwner*>(RigidBody)->GetBodyInstance();
		return (Body != nullptr && Body->IsValidBodyInstance()) ? Body : nullptr;
	}

	/** The first body below Entity, depth first (Entity's own is not considered); null when no descendant has one. */
	inline const FBodyInstance* FindDescendantBody(const verse::entity* Entity)
	{
		if (Entity == nullptr)
		{
			return nullptr;
		}

		const FBodyInstance* Found = nullptr;
		FForEachEntityHelper::ForEachEntityAndDescendants(TNotNull<const verse::entity*>(Entity), [&Found](TNotNull<const verse::entity*> Descendant)
		{
			verse::mesh_component* Mesh = nullptr;
			Found = FindEntityBodyInScene(Descendant, Mesh);
			return Found == nullptr;
		}, /*bIncludeStartingEntity*/ false);
		return Found;
	}

	/** Entity's own body, else the first below it: where the visual debugger files the records of an entity and of what belongs to it. */
	inline const FBodyInstance* FindEntityOrDescendantBody(const verse::entity* Entity)
	{
		verse::mesh_component* Mesh = nullptr;
		if (const FBodyInstance* Own = FindEntityBodyInScene(Entity, Mesh))
		{
			return Own;
		}
		return FindDescendantBody(Entity);
	}

	/** The mesh_component of Entity or of an entity below it whose body in the scene is Body; null when none is. */
	inline const verse::mesh_component* FindBodyOwnerMesh(const verse::entity* Entity, const FBodyInstance& Body)
	{
		if (Entity == nullptr)
		{
			return nullptr;
		}

		const verse::mesh_component* Found = nullptr;
		FForEachEntityHelper::ForEachEntityAndDescendants(TNotNull<const verse::entity*>(Entity), [&Found, &Body](TNotNull<const verse::entity*> Candidate)
		{
			verse::mesh_component* Mesh = nullptr;
			if (FindEntityBodyInScene(Candidate, Mesh) == &Body)
			{
				Found = Mesh;
			}
			return Found == nullptr;
		}, /*bIncludeStartingEntity*/ true);
		return Found;
	}
}

/**
 * ICadenceStateSource over a SceneGraph entity's transform_component. Caches the LOCAL transform, the space transform_component replicates in, so neither the compare nor a restore needs parent maths; transform only, velocity is not part of an entity's state.
 *
 * A client's CMC root, the owning client's or a simulated proxy's, can play back its captures while no predicted write lies within the ring.
 * Beyond the summary, each slot of such a transform records the poses the frame's <predicts>
 * phases read and where the CMC was: a replayed frame poses the transform per phase as it read in the forward
 * frame, and an alignment step interpolates between slots. On the owning client it also records the CMC move they belong to, and a CMC
 * correction shifts the recorded history onto the corrected moves.
 */
class FCadenceEntityTransformStateSource : public ICadenceStateSource
{
public:
	FCadenceEntityTransformStateSource(verse::transform_component* InTransform, verse::possessable_component* InPossessable);
	virtual ~FCadenceEntityTransformStateSource() override;

	virtual void SaveOpaqueState_GameThread(TArray<uint8>& OutBytes) const override;

	virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
	{
		const verse::transform_component* TransformComponent = Transform.Get();
		if (TransformComponent == nullptr)
		{
			return false;
		}
		const FTransform Local = TransformComponent->GetLocalFTransform();
		OutState.X = Local.GetLocation();
		OutState.R = Local.GetRotation();
		OutState.S = Local.GetScale3D();
		OutState.V = FVector::ZeroVector;
		OutState.W = FVector::ZeroVector;
		OutState.bSleeping = false;
		return true;
	}

	virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
	{
		verse::transform_component* TransformComponent = Transform.Get();
		if (TransformComponent == nullptr)
		{
			return false;
		}
		TransformComponent->SetLocalFTransform(FTransform(State.R, State.X, State.S));
		return true;
	}

	virtual bool IsValid_GameThread() const override
	{
		return Transform.IsValid();
	}

	virtual ECadenceStateFields GetComparedFields() const override
	{
		return ECadenceStateFields::TransformOnly | ECadenceStateFields::Scale;
	}

	/**
	 * Predicted Verse code wrote this transform during Frame, through the <predicts> entity setter:
	 * while such a write lies within the ring the transform is the replay's to recompute, idle frames included.
	 * A transform with no such write within the ring is played back.
	 * A replayed write names an older frame and does not move the mark back.
	 */
	virtual void MarkWrittenByPrediction_GameThread(uint64 Frame) override
	{
		LastPredictedWriteFrame = (LastPredictedWriteFrame == TNumericLimits<uint64>::Max()) ? Frame : FMath::Max(LastPredictedWriteFrame, Frame);
	}

	virtual bool HasPredictedWriteSince_GameThread(uint64 Frame) const override
	{
		return LastPredictedWriteFrame != TNumericLimits<uint64>::Max() && LastPredictedWriteFrame >= Frame;
	}

	/** A transform written in a <predicts> handler travels with the <predicts> payload, whose transport knows when a newer one is on its way. */
	virtual bool IsServerStateInFlight_GameThread() const override;

	/** Never for a transform whose replication is off on this client or that something outside Scene Graph drives; on change for one the server replicates to this client and nothing has driven; unknown otherwise. */
	virtual ECadenceServerSends GetServerSends_GameThread() const override;

	virtual int32 GetAttachmentDepth_GameThread() const override
	{
		int32 Depth = 0;
		const verse::transform_component* TransformComponent = Transform.Get();
		const verse::entity* Current = TransformComponent ? TransformComponent->GetEntity() : nullptr;
		/**
		 * Parent or origin, whichever the global follows: that is what a rewind must restore first.
		 * A corrupt hierarchy must not hang the rewind.
		 */
		while (Current != nullptr && Depth <= 64)
		{
			Current = verse::transform_component::GetOriginParentEntity(Current);
			if (Current != nullptr)
			{
				++Depth;
			}
		}
		return Depth;
	}

	/**
	 * The entity origin the transform follows: a replay may find the followed entity gone, another origin in place, or none.
	 * The tag is the origin proxy's identity: replication puts another proxy in place whenever the server changes the origin.
	 * A client alone replays, so a client alone records.
	 * Nothing is recorded while UE::FTransformResimulationUtils::ResimulatesEntityOrigins is false.
	 */
	virtual bool ReadDependentTransform_GameThread(FCadenceDependentTransform& OutDependent) const override
	{
		const verse::transform_component* TransformComponent = Transform.Get();
		const UWorld* World = TransformComponent ? TransformComponent->GetWorld() : nullptr;
		const bool bRecordsOrigin = UE::FTransformResimulationUtils::ResimulatesEntityOrigins() && World != nullptr && World->IsNetMode(NM_Client);
		const verse::origin_proxy* OriginProxy = bRecordsOrigin ? Cast<verse::origin_proxy>(UE::FTransformResimulationUtils::GetOriginProxy(*TransformComponent)) : nullptr;
		if (OriginProxy == nullptr)
		{
			return false;
		}
		OutDependent.Transform = TransformComponent->GetDependentTransform();
		OutDependent.Object = OriginProxy->GetEntity();
		OutDependent.Tag = GetTypeHash(FObjectKey(OriginProxy));
		return true;
	}

	/**
	 * The origin proxy replication left on the transform is kept aside, untouched, and goes back in place for a capture that followed it.
	 * Any other capture gets a proxy of this source's own.
	 * It is on the entity the capture followed while that entity is valid, with the transform the capture recorded as its fallback transform.
	 * A capture that named none has an entity origin taken out, so the transform follows its parent.
	 * Nothing is put in place while UE::FTransformResimulationUtils::ResimulatesEntityOrigins is false, whatever the captures recorded before that.
	 */
	virtual void RestoreDependentTransform_GameThread(const FCadenceDependentTransform* Dependent) override;

	/** The origin proxy replication left goes back in place, or none where it left none. */
	virtual void RestoreLiveDependentTransform_GameThread() override;

	/** Resolved on each call: a pawn that adds its possessable after its first predicted tick was tracked without one, and tracking is never re-offered. */
	virtual const APlayerState* GetDrivingPlayer_GameThread() const override
	{
		return UE::CadenceSceneGraph::ResolvePossessingPlayer(FindPossessable());
	}

	virtual void GetDrivingPlayers_GameThread(TArray<const APlayerState*>& OutPlayers) const override
	{
		const verse::transform_component* TransformComponent = Transform.Get();
		UE::CadenceSceneGraph::ResolveDrivingPlayers(TransformComponent ? TransformComponent->GetEntity() : nullptr, FindPossessable(), OutPlayers);
	}

	const verse::possessable_component* FindPossessable() const
	{
		if (const verse::possessable_component* Captured = Possessable.Get())
		{
			return Captured;
		}
		const verse::transform_component* TransformComponent = Transform.Get();
		const verse::entity* Entity = TransformComponent ? TransformComponent->GetEntity() : nullptr;
		return Entity ? Entity->GetComponentByType<verse::possessable_component>() : nullptr;
	}

	virtual bool GetVisualTransform_GameThread(FTransform& OutWorld) const override
	{
		const verse::transform_component* TransformComponent = Transform.Get();
		if (TransformComponent == nullptr)
		{
			return false;
		}
		OutWorld = TransformComponent->GetGlobalFTransform();
		return true;
	}

	/**
	 * The local transform, the space this source's state is in, and the entity the global follows, parent or origin.
	 * The offset shown is this transform's own error, whatever moved what it follows.
	 */
	virtual bool GetVisualLocalTransform_GameThread(FTransform& OutLocal, const UObject*& OutFollowed) const override
	{
		const verse::transform_component* TransformComponent = Transform.Get();
		if (TransformComponent == nullptr)
		{
			return false;
		}
		const verse::entity* Entity = TransformComponent->GetEntity();
		OutLocal = TransformComponent->GetLocalFTransformUntracked();
		OutFollowed = Entity ? verse::transform_component::GetOriginParentEntity(Entity) : nullptr;
		return true;
	}

	/**
	 * Whatever draws from this transform or from one that follows it reads the drawn pose when the transform changed connector is signaled.
	 * So the offset is not handed to anything here.
	 * See UE::SceneGraphAPI::GetRenderGlobalFTransform, which UCadenceSceneGraphSubsystem::GetRenderTransform_GameThread answers.
	 */
	virtual void SetVisualOffset_GameThread(const FVector* Translation, const FQuat* Rotation, const FVector* Scale) override
	{
		if (verse::transform_component* TransformComponent = Transform.Get())
		{
			TransformComponent->SignalRenderTransformChanged();
		}
	}

	virtual void GetPhysicsBodies_GameThread(TArray<FBodyInstance*>& OutBodies) const override
	{
		verse::mesh_component* Mesh = nullptr;
		if (FBodyInstance* Body = FindBodyInScene(Mesh))
		{
			OutBodies.AddUnique(Body);
		}
	}

	/** A possessed entity often has no mesh of its own and draws through its children's. */
	virtual const FBodyInstance* FindRecordsPhysicsBodyForVD() const override
	{
		const verse::transform_component* TransformComponent = Transform.Get();
		return UE::CadenceSceneGraph::FindDescendantBody(TransformComponent ? TransformComponent->GetEntity() : nullptr);
	}

	/** The pose PushPhysicsBodies_GameThread writes to a mesh's body, read from the mesh: a replayed frame may not have pushed it yet. */
	virtual bool GetBodyOwnerTransformForVD(const FBodyInstance& Body, FTransform& OutWorld) const override
	{
		const verse::transform_component* TransformComponent = Transform.Get();
		const verse::mesh_component* Mesh = UE::CadenceSceneGraph::FindBodyOwnerMesh(TransformComponent ? TransformComponent->GetEntity() : nullptr, Body);
		if (Mesh == nullptr)
		{
			return false;
		}
		OutWorld = Mesh->GetTransform();
		return true;
	}

	/** The entity and its components, the objects that may hold <predicts> vars; the transform component this source is keyed on is visited by the caller. */
	virtual void ForEachRelatedObjectForVD(TFunctionRef<void(const UObject&)> Visit) const override
	{
		const verse::transform_component* TransformComponent = Transform.Get();
		const verse::entity* Entity = TransformComponent ? TransformComponent->GetEntity() : nullptr;
		if (Entity == nullptr)
		{
			return;
		}

		Visit(*Entity);
		FForEachEntityComponentHelper::ForEachComponent(TNotNull<const verse::entity*>(Entity), [&Visit](TNotNull<const verse::component*> Component)
		{
			Visit(*Component);
			return true;
		});
	}

	/** The entity's own push runs in the PhysicsTransformUpdate graph, which a replayed frame never runs. */
	virtual int32 PushPhysicsBodies_GameThread() override
	{
		verse::mesh_component* Mesh = nullptr;
		FBodyInstance* Body = FindBodyInScene(Mesh);
		if (Body == nullptr)
		{
			return 0;
		}

		/** SetTransform first so the rigid body's pose cache matches the body; it skips an unchanged pose, which the direct push then forces. */
		const FTransform Pose = Mesh->GetTransform();
		Mesh->GetRigidBody()->SetTransform(Pose);
		Body->SetBodyTransform(Pose, Body->IsInstanceSimulatingPhysics() ? ETeleportType::ResetPhysics : ETeleportType::None);
		return 1;
	}

	virtual FString GetDebugName() const override
	{
		const verse::transform_component* TransformComponent = Transform.Get();
		return GetNameSafe(TransformComponent ? TransformComponent->GetEntity() : nullptr);
	}

private:
	/** The scale stays: a phase pose and an alignment step's interpolation record location and rotation only. */
	bool SetLocalPose(const FVector& Location, const FQuat& Rotation) const
	{
		verse::transform_component* TransformComponent = Transform.Get();
		if (TransformComponent == nullptr)
		{
			return false;
		}
		FTransform Local = TransformComponent->GetLocalFTransform();
		Local.SetLocation(Location);
		Local.SetRotation(Rotation);
		TransformComponent->SetLocalFTransform(Local);
		return true;
	}

	// A local pose the transform had, with the transform it was relative to when sampled (transform_component's dependent transform) and the CMC move it belonged to.
	struct FMovementPose
	{
		ETickingGroup Phase = TG_PrePhysics;
		FVector Location = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
		FTransform Dependent = FTransform::Identity;
		TOptional<double> MoveKey;
	};

	// What a slot's opaque state holds for a CMC-moved transform: the move and CMC pose the slot ends, what its summary is relative to, and the phase poses of the frame that produced it.
	struct FMovementSlot
	{
		TOptional<double> MoveKey;
		FVector PredictedLocation = FVector::ZeroVector;
		FQuat PredictedRotation = FQuat::Identity;
		FTransform Dependent = FTransform::Identity;

		// Farther from the previous slot than the CMC can travel in a frame, so nothing interpolates into it.
		bool bDiscontinuous = false;

		// In phase order. A phase that read the same pose from the same move as the phase before it gets no entry.
		TArray<FMovementPose, TInlineAllocator<2>> PhasePoses;

		void Write(TArray<uint8>& OutBytes) const;
		bool Read(TConstArrayView<uint8> Bytes);
	};

	// Allocated once the entity resolves to a pawn root a CMC moves on this client: the movement, the frame being recorded and the slot a resim is replaying.
	struct FMovementTracking
	{
		TUniquePtr<FCadenceCharacterMovementPredictor> Predictor;
		TWeakObjectPtr<UCadencePredictsTickSubsystem> PredictsTick;
		FDelegateHandle PhaseHandlersBeginHandle;
		FDelegateHandle PhaseHandlersEndHandle;

		// The local pose an alignment step's phase found the transform in, put back when the phase's handlers are done: the step aligns server state, and the transform holds none.
		TOptional<FMovementPose> AlignmentStepEntryPose;

		TArray<FMovementPose, TInlineAllocator<2>> PendingPhasePoses;
		uint64 PendingFrame = TNumericLimits<uint64>::Max();

		/** The location the last capture recorded, the CMC's or for a root this client does not predict its entity's, and the slot it went to, the baseline the next capture's discontinuity is judged from; a correction that revises that slot revises the baseline with it. */
		TOptional<FVector> LastCapturedLocation;
		uint64 LastCapturedFrame = TNumericLimits<uint64>::Max();

		TOptional<uint64> ResimulatedFrame;
		FMovementSlot ResimulatedSlot;
	};

	void ResolveMovement() const;
	bool HasActiveMovementBinding() const;
	bool IsRecordingMovement() const;
	void HandlePhaseHandlersBegin(ETickingGroup Phase) const;
	void HandlePhaseHandlersEnd(ETickingGroup Phase) const;
	void PoseResimulatedPhase(ETickingGroup Phase) const;
	bool PoseAlignmentStep() const;
	void HandleCorrectionApplied(const FCadenceCharacterMovementPredictor::FCorrection& Correction) const;

	/** The entity's own mesh body only: child entities with bodies are not tracked through this source. */
	FBodyInstance* FindBodyInScene(verse::mesh_component*& OutMesh) const
	{
		const verse::transform_component* TransformComponent = Transform.Get();
		const verse::entity* Entity = TransformComponent ? TransformComponent->GetEntity() : nullptr;
		OutMesh = Entity ? Entity->GetComponentByType<verse::mesh_component>() : nullptr;
		/** In scene before GetRigidBody, which ensures when the mesh has no body yet. */
		verse::rigid_body* RigidBody = (OutMesh != nullptr && OutMesh->IsInScene().IsSet()) ? OutMesh->GetRigidBody().Get() : nullptr;
		if (RigidBody == nullptr || !RigidBody->IsInScene())
		{
			return nullptr;
		}

		FBodyInstance* Body = static_cast<const IPhysicsBodyInstanceOwner*>(RigidBody)->GetBodyInstance();
		return (Body != nullptr && Body->IsValidBodyInstance()) ? Body : nullptr;
	}

	TWeakObjectPtr<verse::transform_component> Transform;
	TWeakObjectPtr<verse::possessable_component> Possessable;
	uint64 LastPredictedWriteFrame = TNumericLimits<uint64>::Max();

	/**
	 * The origin proxy replication left on the transform, null where it left none.
	 * Set from the first capture a replay hands back until the present takes it back.
	 */
	TOptional<TStrongObjectPtr<UObject>> ReplicatedOriginProxy;
	/**
	 * The proxy of this source's own that stands in for a capture whose origin is not the one replication left, or whose entity is gone.
	 * One with no entity is kept from a resimulation to the next.
	 */
	TStrongObjectPtr<verse::entity_origin_proxy> ResimulatedOriginProxy;

	// CMC-only recording state, allocated when the root actor association resolves; a client capture looks again while it hasn't.
	mutable TUniquePtr<FMovementTracking> Movement;
};
