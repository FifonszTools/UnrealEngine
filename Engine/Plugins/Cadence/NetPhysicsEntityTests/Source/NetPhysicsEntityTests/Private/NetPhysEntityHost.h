// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Chaos/PhysicsObject.h"
#include "Containers/Array.h"
#include "Delegates/IDelegateInstance.h"
#include "EntityTestUtils.h"
#include "Math/Quat.h"
#include "Math/Transform.h"
#include "Math/Vector.h"
#include "NetPhysTestHost.h"
#include "UObject/Object.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

class AActor;
class UWorld;

namespace verse
{
	class entity;
	class net_phys_box_mesh_component;
	class FVerseRigidBody;
}

namespace UE::NetPhysics::Tests
{

/** Bodies as Scene Graph entities with a box mesh whose part is made dynamic: the physics replication component carries their movement. */
class FNetPhysEntityHost : public IHost
{
public:
	virtual FName GetName() const override;
	virtual ENetPhysHostCapability GetCapabilities() const override;
	virtual void PrepareWorlds(FNetPhysWorldOptions& WorldOptions) override;
	virtual void Initialize(FNetPhysFixture& InFixture) override;
	virtual void Shutdown() override;
	virtual void OnWorldsDestroyed() override;
	virtual void OnBeforeFrame() override;
	virtual void SpawnFloor(float TopZ) override;
	virtual FNetPhysBodyId SpawnBody(const FNetPhysBodyParams& Params) override;
	virtual int32 NumBodies() const override;
	virtual float GetBodyHalfHeight() const override;
	virtual Chaos::FConstPhysicsObjectHandle GetPhysicsObject(FNetPhysBodyId Body, int32 WorldIndex) const override;
	virtual void SetBodyMode(FNetPhysBodyId Body, int32 WorldIndex, EPhysicsReplicationMode Mode) override;
	virtual void TeleportBody(FNetPhysBodyId Body, const FVector& Location, const FQuat& Rotation, ENetPhysTeleport Teleport) override;
	virtual void SetBodyLinearVelocity(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Velocity) override;
	virtual void AddBodyImpulse(FNetPhysBodyId Body, int32 WorldIndex, const FVector& VelocityChange) override;
	virtual void SetBodySimulatePhysics(FNetPhysBodyId Body, int32 WorldIndex, bool bSimulate) override;
	virtual void SetBodyCollisionEnabled(FNetPhysBodyId Body, int32 WorldIndex, bool bEnabled) override;
	virtual void PutBodyToSleep(FNetPhysBodyId Body, int32 WorldIndex) override;
	virtual void SetBodyReplicatesMovement(FNetPhysBodyId Body, bool bReplicates) override;
	virtual void DestroyBody(FNetPhysBodyId Body) override;
	virtual bool DoesBodyExist(FNetPhysBodyId Body, int32 WorldIndex) const override;
	virtual bool GetStatus(FNetPhysBodyId Body, int32 ClientIndex, FNetPhysBodyStatus& OutStatus) const override;
	virtual bool GetReceivedMovement(FNetPhysBodyId Body, int32 ClientIndex, FNetPhysReceivedMovement& OutMovement) const override;
	virtual bool GetServerMovement(FNetPhysBodyId Body, FNetPhysReceivedMovement& OutMovement) const override;
	virtual bool GetRenderedPose(FNetPhysBodyId Body, int32 WorldIndex, FNetPhysRenderedPose& OutPose) const override;
	virtual FNetPhysBodyId SpawnPawn(const FVector& Location, int32 OwnerClient) override;
	virtual bool IsPawnControlledByOwner(FNetPhysBodyId Pawn) const override;
	virtual void SetPawnMoveInput(FNetPhysBodyId Pawn, const FVector2D& MoveInput) override;
	virtual TArray<FNetPhysPawnCallbackRow> GetPawnCallbackRows(FNetPhysBodyId Pawn, int32 WorldIndex) const override;
	virtual int32 GetPawnNumFirstResimSteps(FNetPhysBodyId Pawn, int32 WorldIndex) const override;

	static ENetPhysHostCapability GetStaticCapabilities();

	/** True when the client entity of the body has a physics replication component and the replication bridge maps the server's to it. */
	bool IsReplicationComponentBridged(FNetPhysBodyId Body, int32 ClientIndex) const;

	/** Bodies spawned from now on are made dynamic as they spawn instead of once every client has them. */
	void SetMakeDynamicAtSpawn(bool bAtSpawn);

	/** Writes gravity on the server's body instance, as game code writing a physics property does. */
	void SetServerBodyGravity(FNetPhysBodyId Body, bool bEnabled);

	/** Writes continuous collision detection on the server's body instance. */
	void SetServerBodyCCD(FNetPhysBodyId Body, bool bEnabled);

	/** Writes the sleep type of the part's physics properties on the server, which replicates it: never-sleep, or the sleep of the body's material. */
	void SetServerSleepType(FNetPhysBodyId Body, bool bNeverSleep);

	/** The ways game code moves an entity body to another place. */
	enum class ETeleportEntry : uint8
	{
		/** A write of the entity's global transform. */
		GlobalTransform,
		/** The rigid body's global translation and rotation setters. */
		RigidBodySetters,
		/** The physics transform write of the physics properties: a solver command. */
		PhysicsTransform,
		/** The rigid body's global mass translation setter. */
		MassTranslation,
	};

	/** Moves the body in one world by one entry point. */
	void TeleportBodyBy(FNetPhysBodyId Body, int32 WorldIndex, ETeleportEntry Entry, const FVector& Location, const FQuat& Rotation);

	/** The entity's global transform in one world; identity while the body is not there. */
	FTransform GetBodyGlobalTransform(FNetPhysBodyId Body, int32 WorldIndex) const;

	/** Writes the scale of the entity's local transform in one world. */
	void SetBodyScale(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Scale);

	/** The scale the physics body of one world has; zero while the body is not there. */
	FVector GetBodyInstanceScale(FNetPhysBodyId Body, int32 WorldIndex) const;

	/** What a case writes through the has_dynamics interface of the part. */
	enum class EDynamicsWrite : uint8
	{
		LinearImpulse,
		Force,
		LinearVelocity,
		MaxLinearVelocity,
	};

	/** Calls the part's has_dynamics interface in one world; Value in engine units (kg cm/s, kg cm/s^2, cm/s; the limit in X). */
	void WriteBodyDynamics(FNetPhysBodyId Body, int32 WorldIndex, EDynamicsWrite Write, const FVector& Value);

	/** What a case writes through the physics properties interface of the part, each a solver command. */
	enum class EPropertiesWrite : uint8
	{
		GravityOn,
		GravityOff,
		LinearVelocity,
		AngularVelocity,
	};

	/** Calls the part's physics properties interface in one world; Value in cm/s or rad/s. */
	void WriteBodyProperties(FNetPhysBodyId Body, int32 WorldIndex, EPropertiesWrite Write, const FVector& Value);

	/** Makes the body dynamic or kinematic in one world through the rigid body alone, which tells nothing else. */
	void SetBodyDynamicThroughRigidBody(FNetPhysBodyId Body, int32 WorldIndex, bool bDynamic);

	/** Sets the mesh's collidable and queryable flags on the server; both off removes the physics body, either on makes a new one. */
	void SetServerMeshCollision(FNetPhysBodyId Body, bool bCollidable, bool bQueryable);

	/** Turns the part's collision on or off on the server through has_collision: per-shape flags, the body stays. */
	void SetServerPartCollidable(FNetPhysBodyId Body, bool bCollidable);

	/** Takes the body's entity out of the scene on the server. */
	void RemoveBodyFromScene(FNetPhysBodyId Body);

	/** Puts an entity taken out of the scene back under the simulation entity on the server. */
	void AddBodyToScene(FNetPhysBodyId Body);

	/** What is in place when a body's entity begins simulation, set while the entity is still outside the scene. */
	struct FSpawnShape
	{
		/** The entity has a rigid body component set dynamic, which makes the body dynamic as the entity initializes; has_dynamics is not told unless bHasDynamicsDynamic says so. */
		bool bRigidBodyComponentDynamic = false;
		/** has_dynamics is told the body is dynamic as the entity enters the scene. */
		bool bHasDynamicsDynamic = false;
		/** The mesh neither collides nor answers queries, so it has no physics body; a body asked to simulate is made dynamic through has_dynamics as it spawns. */
		bool bCollisionOff = false;
	};

	/** Spawns a body whose entity is put together outside the scene as Shape says and then enters it. */
	FNetPhysBodyId SpawnShapedBody(const FNetPhysBodyParams& Params, const FSpawnShape& Shape);

	/** Spawns a body carried by the kit's test actor instead of an entity: actor and entity bodies in one world. Only its physics object is read; no entity operation applies to it. */
	FNetPhysBodyId SpawnActorBody(const FNetPhysBodyParams& Params);

	/** Spawns a body whose entity is a child of another body's entity; Params.Location is its global location. */
	FNetPhysBodyId SpawnChildBody(const FNetPhysBodyParams& Params, FNetPhysBodyId Parent);

	/** Traces a line through one world's physics scene as a query of the framework does, pushing the frame's pending entity moves onto their bodies first; true with the hit location when the first thing it hits is the body. */
	bool TraceBody(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Start, const FVector& End, FVector& OutHitLocation) const;

	/** As TraceBody without the push of pending entity moves: what an engine query that bypasses the framework sees. */
	bool TraceBodyRaw(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Start, const FVector& End, FVector& OutHitLocation) const;

	/** True while the body's rigid body in that world is flagged dynamic. */
	bool IsBodyDynamic(FNetPhysBodyId Body, int32 WorldIndex) const;

	/** True while the body's entity has a physics replication component in that world. */
	bool HasReplicationComponent(FNetPhysBodyId Body, int32 WorldIndex) const;

	/** The teleport sequence of the movement state the component of one world holds: gathered on the server, received on a client. INDEX_NONE without a component. */
	int32 GetMovementTeleportSeq(FNetPhysBodyId Body, int32 WorldIndex) const;

	/** The movement state the server's component gathered last; false without a component. */
	bool GetGatheredMovement(FNetPhysBodyId Body, FNetPhysReceivedMovement& OutMovement) const;

	/** Registers or unregisters the body as a focal particle of one client's replication LOD. */
	void SetBodyIsFocal(FNetPhysBodyId Body, int32 ClientIndex, bool bFocal);

	/** One announcement that the physics of an entity body started or stopped simulating. */
	struct FSimulationAnnouncement
	{
		int32 WorldIndex = INDEX_NONE;
		Chaos::FConstPhysicsObjectHandle PhysicsObject = nullptr;
		bool bStarted = false;
	};

	/** Every announcement since the fixture was set up, oldest first. */
	const TArray<FSimulationAnnouncement>& GetSimulationAnnouncements() const
	{
		return SimulationAnnouncements;
	}

private:
	struct FBody
	{
		TWeakObjectPtr<verse::entity> ServerEntity;
		/** Set for a body an actor carries; it has no entity. */
		TWeakObjectPtr<AActor> ServerActor;
		bool bIsActor = false;
		FNetPhysBodyParams Params;
		/** Indexed by world: the entity last found there, which stands in once the server's is gone. */
		TArray<TWeakObjectPtr<verse::entity>> KnownEntities;
		/** Indexed by world: the body instance was given the spawn parameters nothing replicates. */
		TArray<bool> bConfigured;
		/** Indexed by world: the physics object that was configured; a new one has the parameters still to get. */
		TArray<Chaos::FConstPhysicsObjectHandle> ConfiguredObjects;
		bool bMadeDynamic = false;
		bool bVelocitySet = false;
		/** Indexed by world: the entity that was given the settings component. */
		TArray<TWeakObjectPtr<verse::entity>> SettingsEntities;
	};

	/** The body's entity in one world; null until it has replicated there. */
	verse::entity* FindEntity(const FBody& Body, int32 WorldIndex) const;
	verse::net_phys_box_mesh_component* FindMesh(const FBody& Body, int32 WorldIndex) const;
	/** The mesh's rigid body in one world once it has a physics object. */
	verse::FVerseRigidBody* FindRigidBody(const FBody& Body, int32 WorldIndex) const;
	verse::FVerseRigidBody* FindRigidBody(FNetPhysBodyId Body, int32 WorldIndex) const;
	verse::entity* SpawnBoxEntity(const FTransform& Transform);
	/** As SpawnBoxEntity for an entity that does not replicate: it exists on the server alone. */
	verse::entity* SpawnServerOnlyBoxEntity(const FTransform& Transform);
	bool TraceBodyWith(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Start, const FVector& End, bool bFlushEntityMoves, FVector& OutHitLocation) const;
	/** As SpawnBoxEntity, under Parent instead of the simulation entity. */
	verse::entity* SpawnBoxEntityUnder(verse::entity* Parent, const FTransform& Transform);
	void OnSimulationAnnounced(UWorld* World, Chaos::FPhysicsObjectHandle PhysicsObject, bool bStarted);
	/** Gives one world's body instance the spawn parameters and, on the server, makes the body dynamic once every client has it. */
	void PrepareBody(FBody& Body, int32 WorldIndex);
	bool IsBodyReady(const FBody& Body, int32 WorldIndex) const;
	/** Gives one world's entity the settings component whose data asset holds the body's settings; false when a property of the asset was not found. */
	bool AddSettingsComponent(const FBody& Body, verse::entity* Entity);

	FSetupEntityNetTests SetupNetTests;
	FNetPhysFixture* Fixture = nullptr;
	TArray<FBody> Bodies;
	TWeakObjectPtr<verse::entity> ServerFloor;
	TArray<FSimulationAnnouncement> SimulationAnnouncements;
	FDelegateHandle SimulationStartedHandle;
	FDelegateHandle SimulationStoppedHandle;
	/** The component that stands for an entity body when the replication status is read. */
	TStrongObjectPtr<UObject> StatusProbe;
	mutable float MeshHalfExtent = 0.0f;
	bool bPrepared = false;
	bool bMakeDynamicAtSpawn = false;
};

/** The name of the Entity host. */
FName GetEntityHostName();

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
