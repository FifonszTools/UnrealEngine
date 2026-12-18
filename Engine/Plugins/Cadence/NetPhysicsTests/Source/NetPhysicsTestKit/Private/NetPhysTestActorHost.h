// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "NetPhysTestHost.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

class AActor;
class AFieldSystemActor;
class ANetPhysTestCollection;
class ANetPhysTestFloor;
class UNetPhysTestJointBreakCounter;
class ANetPhysTestRespawner;
class UPhysicsConstraintComponent;
class ANetPhysTestPawn;
class ANetPhysTestSafeAsyncTicker;
class ANetPhysTestSafeRelay;
class ANetPhysTestCallbackOwner;
class ANetPhysTestClientImpulseRelay;
class ANetPhysTestCharacter;
class UClusterUnionComponent;

namespace UE::NetPhysics::Tests
{

struct FNetPhysGameplayRig;

/** Bodies as actors with a simulated box root and replicated movement. */
class FNetPhysActorHost : public IHost
{
public:
	virtual FName GetName() const override;
	virtual ENetPhysHostCapability GetCapabilities() const override;
	virtual void Initialize(FNetPhysFixture& InFixture) override;
	virtual void Shutdown() override;
	virtual void SpawnFloor(float TopZ) override;
	virtual FNetPhysBodyId SpawnBody(const FNetPhysBodyParams& Params) override;
	virtual int32 NumBodies() const override;
	virtual float GetBodyHalfHeight() const override;
	virtual float GetBodyRelevancyDistance() const override;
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
	virtual void SubmitBodyTarget(FNetPhysBodyId Body, int32 ClientIndex, const FNetPhysReceivedMovement& State) override;
	virtual void SetBodyDormant(FNetPhysBodyId Body, bool bDormant) override;
	virtual void SetBodyAutonomousProxy(FNetPhysBodyId Body, bool bAutonomous) override;
	virtual bool IsBodyAutonomousProxy(FNetPhysBodyId Body, int32 ClientIndex) const override;
	virtual void SetBodyReplicatePhysicsToAutonomousProxy(FNetPhysBodyId Body, int32 WorldIndex, bool bReplicate) override;
	virtual bool GetRenderedPose(FNetPhysBodyId Body, int32 WorldIndex, FNetPhysRenderedPose& OutPose) const override;
	virtual void PushBody(FNetPhysBodyId Body, int32 WorldIndex, const FNetPhysBodyPush& Push) override;
	virtual void SetBodyAngularVelocity(FNetPhysBodyId Body, int32 WorldIndex, const FVector& DegreesPerSecond) override;
	virtual int32 AddJoint(int32 WorldIndex, const FNetPhysJointParams& Params) override;
	virtual bool IsJointBroken(int32 WorldIndex, int32 JointIndex) const override;
	virtual void SpawnTerrain(ENetPhysTerrain Kind, const FVector& Location) override;
	virtual double GetTerrainHeight(double OffsetX, double OffsetY) const override;
	virtual FNetPhysBodyId SpawnPawn(const FVector& Location, int32 OwnerClient) override;
	virtual bool IsPawnControlledByOwner(FNetPhysBodyId Pawn) const override;
	virtual void SetPawnMoveInput(FNetPhysBodyId Pawn, const FVector2D& MoveInput) override;
	virtual TArray<FNetPhysPawnCallbackRow> GetPawnCallbackRows(FNetPhysBodyId Pawn, int32 WorldIndex) const override;
	virtual int32 GetPawnNumFirstResimSteps(FNetPhysBodyId Pawn, int32 WorldIndex) const override;
	virtual FNetPhysBodyId SpawnPawn(const FNetPhysPawnParams& Params) override;
	virtual void PossessPawn(FNetPhysBodyId Pawn, int32 OwnerClient) override;
	virtual void PossessPawnByLocalPlayer(FNetPhysBodyId Pawn) override;
	virtual void SetPawnMoveInputInWorld(FNetPhysBodyId Pawn, int32 WorldIndex, const FVector2D& MoveInput) override;
	virtual void ApplyPawnOperation(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysPawnOperation Operation) override;
	virtual void SetPawnPhysicsObject(FNetPhysBodyId Pawn, int32 WorldIndex, FNetPhysBodyId Body) override;
	virtual FNetPhysPawnFlowStatus GetPawnFlowStatus(FNetPhysBodyId Pawn, int32 WorldIndex) const override;
	virtual FNetPhysPawnHistoryEntry GetPawnHistoryEntry(FNetPhysBodyId Pawn, int32 WorldIndex, bool bStateHistory, int32 ServerFrame) const override;
	virtual void SetPawnCompareFlags(FNetPhysBodyId Pawn, int32 WorldIndex, bool bCompareInput, bool bCompareState, bool bCompareStateIncludeSimProxies) override;
	virtual void SetPawnStateComparesCharge(FNetPhysBodyId Pawn, int32 WorldIndex, bool bCompares) override;
	virtual void SetPawnCharge(FNetPhysBodyId Pawn, int32 WorldIndex, float Charge) override;
	virtual void StampNextPawnInputAhead(FNetPhysBodyId Pawn, int32 WorldIndex, int32 NumFrames) override;
	virtual void DestroyPawnDrive(FNetPhysBodyId Pawn, int32 WorldIndex) override;
	virtual FNetPhysPawnStatus GetPawnStatus(FNetPhysBodyId Pawn, int32 WorldIndex) const override;
	virtual TArray<FNetPhysChannelEntry> GetPawnChannelEntries(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysPawnChannel Channel) const override;
	virtual int32 GetPawnChannelSize(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysPawnChannel Channel) const override;
	virtual FNetPhysPawnTransportStatus GetPawnTransportStatus(FNetPhysBodyId Pawn, int32 WorldIndex) const override;
	virtual FNetPhysBodyId GetPawnSecondBody(FNetPhysBodyId Pawn) const override;
	virtual void SetPawnSnapshotTypeRegistered(bool bRegistered, bool bReplicateMovement) override;
	virtual void SetBodyLodFocal(FNetPhysBodyId Body, int32 WorldIndex, bool bFocal) override;
	virtual void AddBodyLodFocalSettings(FNetPhysBodyId Body, int32 WorldIndex) override;
	virtual void AddBodyForce(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Acceleration) override;
	virtual void SetBodyPose(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Location, const FQuat& Rotation) override;
	virtual UObject* GetBodyObject(FNetPhysBodyId Body, int32 WorldIndex) const override;
	virtual void PrepareBodyCommands() override;
	virtual int32 SendBodyCommand(FNetPhysBodyId Body, const FNetPhysBodyCommand& Command) override;
	virtual TArray<FNetPhysBodyCommandRun> GetBodyCommandRuns(int32 WorldIndex) const override;
	virtual void StartBodyAsyncTick(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Acceleration) override;
	virtual TArray<FNetPhysAsyncTickRow> GetBodyAsyncTicks(FNetPhysBodyId Body, int32 WorldIndex) const override;
	virtual void StartCountingBodyEvents(FNetPhysBodyId Body, int32 WorldIndex) override;
	virtual FNetPhysBodyEventCounts GetBodyEventCounts(FNetPhysBodyId Body, int32 WorldIndex) const override;
	virtual void AttachBody(FNetPhysBodyId Body, FNetPhysBodyId Parent, bool bWeld) override;
	virtual void DetachBody(FNetPhysBodyId Body) override;
	virtual void SetBodyOwner(FNetPhysBodyId Body, int32 OwnerClient) override;
	virtual void RecreateBodyPhysicsState(FNetPhysBodyId Body, int32 WorldIndex) override;
	virtual void SetBodyNeverSleeps(FNetPhysBodyId Body, int32 WorldIndex, bool bNeverSleeps) override;
	virtual void EnqueuePawnAction(FNetPhysBodyId Pawn, int32 WorldIndex, const FNetPhysActionRequest& Request) override;
	virtual FNetPhysPawnActionLog GetPawnActionLog(FNetPhysBodyId Pawn, int32 WorldIndex) const override;
	virtual uint32 GetPawnActionSourceId(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysActionSource Source, FNetPhysBodyId SourceBody) const override;
	virtual void SetPawnActionHandler(FNetPhysBodyId Pawn, int32 WorldIndex, bool bEnabled) override;
	virtual void SendPawnActionToServer(FNetPhysBodyId Pawn, int32 WorldIndex, const FNetPhysActionRequest& Request, uint16 ActionId, int32 ServerFrame) override;
	virtual void SetPawnActionOtherBody(FNetPhysBodyId Pawn, int32 WorldIndex, FNetPhysBodyId Body) override;
	virtual void ApplyRadialForceField(int32 WorldIndex, const FVector& Center, float Magnitude) override;
	virtual FNetPhysBodyId SpawnPlatform(const FNetPhysPlatformParams& Params) override;
	virtual void RespawnBodyByNotify(FNetPhysBodyId Body, const FVector& Location) override;
	virtual int32 GetNumRespawnsByNotify(int32 WorldIndex) const override;
	virtual void SetPawnActionEffect(FNetPhysBodyId Pawn, int32 WorldIndex, const FNetPhysActionEffect& Effect) override;
	virtual void RemoveJoint(int32 WorldIndex, int32 JointIndex) override;
	virtual void AddForceVolume(const FNetPhysForceVolumeParams& Params) override;
	virtual void StartPlatform(FNetPhysBodyId Platform, int32 StartServerFrame) override;
	virtual void PrepareClientImpulses(int32 ClientIndex) override;
	virtual int32 SendClientImpulse(int32 ClientIndex, FNetPhysBodyId Body, const FVector& VelocityChange) override;
	virtual TArray<FNetPhysClientImpulseRun> GetClientImpulseRuns(int32 WorldIndex) const override;

	virtual FNetPhysCollectionId SpawnCollection(const FNetPhysCollectionParams& Params) override;
	virtual FNetPhysCollectionState GetCollectionState(FNetPhysCollectionId Collection, int32 WorldIndex) const override;
	virtual FNetPhysCollectionPhysicsState GetCollectionPhysicsState(FNetPhysCollectionId Collection, int32 WorldIndex) const override;
	virtual void ApplyCollectionStrain(FNetPhysCollectionId Collection, int32 WorldIndex, const FVector& Location, float Radius, float Strain) override;
	virtual void ApplyCollectionLinearVelocity(FNetPhysCollectionId Collection, int32 WorldIndex, int32 PieceIndex, const FVector& Velocity) override;
	virtual void ApplyCollectionAngularVelocity(FNetPhysCollectionId Collection, int32 WorldIndex, int32 PieceIndex, const FVector& DegreesPerSecond) override;
	virtual void ApplyCollectionField(FNetPhysCollectionId Collection, int32 WorldIndex, const FNetPhysCollectionField& Field) override;
	virtual void StartCountingJointBreaks(int32 WorldIndex, int32 JointIndex) override;
	virtual int32 GetNumJointBreakEvents(int32 WorldIndex, int32 JointIndex) const override;

	virtual FNetPhysBodyId SpawnClusterUnion(const FNetPhysClusterUnionParams& Params) override;
	virtual void AddClusterUnionChild(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysBodyId Child) override;
	virtual void RemoveClusterUnionChild(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysBodyId Child) override;
	virtual FNetPhysClusterUnionState GetClusterUnionState(FNetPhysBodyId Union, int32 WorldIndex) const override;
	virtual void AddClusterUnionCollection(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysCollectionId Collection) override;
	virtual void RemoveClusterUnionCollection(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysCollectionId Collection) override;
	virtual void SetClusterUnionRigidState(FNetPhysBodyId Union, int32 WorldIndex, ENetPhysRigidState RigidState) override;
	virtual FNetPhysBodyId SpawnCharacter(const FNetPhysCharacterParams& Params) override;
	virtual void SetCharacterMoveInput(FNetPhysBodyId Character, const FVector2D& MoveInput) override;
	virtual FNetPhysCharacterState GetCharacterState(FNetPhysBodyId Character, int32 WorldIndex) const override;
	virtual int32 ApplyCharacterAction(FNetPhysBodyId Character, FNetPhysBodyId Body, const FNetPhysCharacterAction& Action) override;
	virtual FNetPhysBodyId SpawnBodyOfClass(const FNetPhysActorBodyParams& Params) override;

	static ENetPhysHostCapability GetStaticCapabilities();

private:
	/** The body's actor in one world; null until it has replicated there and begun play. */
	AActor* FindBody(FNetPhysBodyId Body, int32 WorldIndex) const;
	ANetPhysTestPawn* FindPawn(FNetPhysBodyId Pawn, int32 WorldIndex) const;
	/** The drive of a pawn, or of an actor that is no pawn and has one, in one world. */
	UNetPhysTestDriveComponent* FindDrive(FNetPhysBodyId Pawn, int32 WorldIndex) const;
	FNetPhysBodyId SpawnDrivenActor(const FNetPhysPawnParams& Params);
	/** True for the index a pawn's second body was given. */
	bool IsSecondBody(FNetPhysBodyId Body) const;
	FNetPhysBodyId SpawnSphereBody(const FNetPhysBodyParams& Params, const FTransform& Transform);
	/** A body whose root is a static mesh of the engine's basic shapes. */
	FNetPhysBodyId SpawnMeshBody(const FNetPhysBodyParams& Params, const FTransform& Transform);
	FNetPhysBodyId SpawnRagdollBody(const FNetPhysBodyParams& Params, const FTransform& Transform);
	/** The pawn class that is built as Params say; null for a combination no class is. */
	static UClass* SelectPawnClass(const FNetPhysPawnParams& Params);
	/** The body's simulated root in one world, under that world's GWorld scope when a caller needs one. */
	UPrimitiveComponent* FindRoot(FNetPhysBodyId Body, int32 WorldIndex) const;

	/** The class of a pawn with networked actions that is built as Params say; null for a combination no class is. */
	static UClass* SelectActionPawnClass(const FNetPhysPawnParams& Params);
	/** What a pawn or actor with networked actions is given before it finishes spawning. */
	static void PrepareActionPawn(AActor& Pawn, const FNetPhysPawnParams& Params);
	FNetPhysBodyId SpawnActionActor(const FNetPhysPawnParams& Params);
	UNetPhysTestActionComponent* FindActionComponent(FNetPhysBodyId Pawn, int32 WorldIndex) const;
	/** The object a request with an object source names in one world; null for an id source. */
	const UObject* FindActionSource(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysActionSource Source, int32 SourceBodyIndex) const;

	/** Indexed by world, then by body: the action log of a pawn that was read there, kept past the pawn. */
	mutable TArray<TArray<TSharedPtr<FNetPhysTestActionLog, ESPMode::ThreadSafe>>> ActionLogs;
	/** Indexed by world: an actor that exists in that world alone. */
	mutable TArray<TWeakObjectPtr<AActor>> LocalActionSources;
	/** What carries respawn orders from the server to every client; spawned on first use. */
	TWeakObjectPtr<ANetPhysTestRespawner> ServerRespawner;
	/** The collection's actor in one world; null until it has replicated there and begun play. */
	ANetPhysTestCollection* FindCollection(FNetPhysCollectionId Collection, int32 WorldIndex) const;

	TArray<TWeakObjectPtr<ANetPhysTestCollection>> ServerCollections;
	/** Indexed by world, then by joint. */
	TArray<TArray<TWeakObjectPtr<UNetPhysTestJointBreakCounter>>> JointBreakCounters;
	/** The cluster union of a body that is one, in one world; null for any other body. */
	UClusterUnionComponent* FindClusterUnion(FNetPhysBodyId Union, int32 WorldIndex) const;
	/** The character of a body that is one, in one world; null for any other body. */
	ANetPhysTestCharacter* FindCharacter(FNetPhysBodyId Character, int32 WorldIndex) const;
	FNetPhysFixture* Fixture = nullptr;
	/** Indexed by world, then by pawn: what gives a pawn's actions their effects there. Kept until the host is gone: the network physics component holds it by raw pointer. */
	TArray<TArray<TSharedPtr<FNetPhysGameplayRig, ESPMode::ThreadSafe>>> GameplayRigs;
	/** Indexed by world: the actor that frees the sim callbacks the host registered there for a case. */
	TArray<TWeakObjectPtr<ANetPhysTestCallbackOwner>> CallbackOwners;
	/** Indexed by client: what that client sends the server impulses through, as the server has it. */
	TArray<TWeakObjectPtr<ANetPhysTestClientImpulseRelay>> ClientImpulseRelays;
	int32 NumClientImpulsesSent = 0;
	TArray<TWeakObjectPtr<AActor>> ServerBodies;
	/** Indexed by world, then by body: the copy of a body last found in a client world. */
	mutable TArray<TArray<TWeakObjectPtr<AActor>>> ClientBodies;
	/** For a pawn, the client that owns it; INDEX_NONE for a plain body. */
	TArray<int32> OwnerClients;
	/** Indexed by world, then by body: the callback log of a pawn whose status was read there, kept past the pawn. */
	mutable TArray<TArray<TSharedPtr<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe>>> PawnLogs;
	/** What carries body commands from the server to every machine; spawned on first use. */
	TWeakObjectPtr<ANetPhysTestSafeRelay> ServerRelay;
	int32 NumCommandsSent = 0;
	/** Indexed by world, then by body: the fixed-tick game code started for a body there. */
	TArray<TArray<TWeakObjectPtr<ANetPhysTestSafeAsyncTicker>>> AsyncTickers;
	/** Indexed by world: the actor whose field system component applies the fields of that world. */
	TArray<TWeakObjectPtr<AFieldSystemActor>> FieldActors;
	TWeakObjectPtr<ANetPhysTestFloor> ServerFloor;
	/** For the first body of a pawn with two, the index of its second; the second body is the same actor under another index. */
	TMap<int32, int32> SecondBodies;
	bool bSnapshotTypeRegistered = false;
	/** Indexed by world, then by joint. */
	TArray<TArray<TWeakObjectPtr<UPhysicsConstraintComponent>>> Joints;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
