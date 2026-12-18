// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Chaos/PhysicsObject.h"
#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Engine/EngineTypes.h"
#include "Math/Quat.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "NetPhysTestConsumerTypes.h"
#include "NetPhysTestDestructionTypes.h"
#include "NetPhysTestDriver.h"
#include "NetPhysTestGameplayTypes.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestPawnFlowFlags.h"
#include "NetPhysTestPawnActions.h"
#include "NetPhysTestPending.h"
#include "NetPhysTestPlatformTypes.h"
#include "NetPhysTestSafeTypes.h"
#include "Physics/NetworkPhysicsSettingsComponent.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * The host seam of the networked physics tests: what carries a body and its network physics on the game side. A case
 * asks a host for a body, its physics object per world, its mode and its replication status, and names no actor type.
 */
namespace UE::NetPhysics::Tests
{

class FNetPhysFixture;

/** A body a host spawned, valid for the life of the fixture. */
struct FNetPhysBodyId
{
	int32 Index = INDEX_NONE;

	bool IsValid() const
	{
		return Index != INDEX_NONE;
	}
};

/** Per-actor network physics settings a body carries in the data asset of a settings component; a toggle left off leaves the project or console value in force. */
struct FNetPhysBodySettings
{
	bool bOverrideSimProxyRepMode = false;
	EPhysicsReplicationMode SimProxyRepMode = EPhysicsReplicationMode::PredictiveInterpolation;
	bool bOverrideResimulationErrorPositionThreshold = false;
	/** In cm. */
	float ResimulationErrorPositionThreshold = 10.0f;
	bool bOverrideResimErrorInterpolationSettings = false;
	/** In seconds; the asset's other error correction values keep their defaults. */
	float ResimErrorCorrectionDuration = 0.3f;
};

/** The shape of a body's one collision primitive. */
enum class ENetPhysBodyShape : uint8
{
	Box,
	/** A ball whose radius is the X half extent. */
	Sphere,
	/** A static mesh of the engine's basic shapes with the collision the mesh has: HalfExtent is half its size along each axis, and it carries no settings component. */
	Cylinder,
	Cone,
	/** A skeletal mesh of the engine's content with its physics asset, every body of it simulated: the root body is the one replicated and recorded. Location is where its feet are; size, mass, damping and sleep are the asset's. */
	Ragdoll,
};

struct FNetPhysBodyParams
{
	EPhysicsReplicationMode Mode = EPhysicsReplicationMode::Resimulation;
	/** Of the body's centre. */
	FVector Location = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	/** Set on the server when the body spawns. */
	FVector LinearVelocity = FVector::ZeroVector;
	/** In degrees per second, set on the server when the body spawns. */
	FVector AngularVelocity = FVector::ZeroVector;
	bool bEnableGravity = true;
	/** False: the body never sleeps. */
	bool bAllowSleep = false;
	/** False: the body starts kinematic. */
	bool bSimulatePhysics = true;
	bool bUseCCD = false;
	/** Half the size of the box along each axis, in cm. */
	FVector HalfExtent = FVector(50.0);
	ENetPhysBodyShape Shape = ENetPhysBodyShape::Box;
	float MassKg = 100.0f;
	float LinearDamping = 0.01f;
	float AngularDamping = 0.0f;
	/** How often the server considers the body for replication, per second. */
	float NetUpdateFrequency = 100.0f;
	EVectorQuantization LocationQuantization = EVectorQuantization::RoundWholeNumber;
	EVectorQuantization VelocityQuantization = EVectorQuantization::RoundWholeNumber;
	ERotatorQuantization RotationQuantization = ERotatorQuantization::ByteComponents;
	/** True: the body is not replicated, so it exists on the server alone and has no physics object in a client world. */
	bool bServerOnly = false;
	/** True: the body carries a network physics settings component on every machine, whose data asset holds Settings. */
	bool bHasSettings = false;
	FNetPhysBodySettings Settings;
	/** True: the body's surface has a physical material of its own with the two values below, made on every machine. */
	bool bHasMaterial = false;
	float Friction = 0.7f;
	float Restitution = 0.3f;
	/** False, for a box body: it is relevant to a client only while it is within GetBodyRelevancyDistance of the client's view. */
	bool bAlwaysRelevant = true;
};

/** A joint that holds a body to another or to the world. Joints are not replicated: a case makes one in every world, as a map has it on every machine. */
struct FNetPhysJointParams
{
	FNetPhysBodyId Body;
	/** Invalid: the joint holds Body to the world. */
	FNetPhysBodyId OtherBody;
	/** Where the joint is, in the world. */
	FVector Location = FVector::ZeroVector;
	/** The force the joint breaks at; 0: it does not break. */
	float LinearBreakForce = 0.0f;
	/** True: Body can slide along the world X axis, and the joint drives it to DriveOffset from where it is as a damped spring whose two strengths are accelerations. */
	bool bDriveAlongX = false;
	float DriveOffset = 0.0f;
	float DriveStiffness = 0.0f;
	float DriveDamping = 0.0f;
};

/** A static surface for bodies to land on. */
enum class ENetPhysTerrain : uint8
{
	/** Triangles as collision. */
	TriangleMesh,
	/** A height field as collision, as a landscape has. */
	HeightField,
};

/** How a body is pushed from the game thread. */
enum class ENetPhysBodyPush : uint8
{
	/** Vector is an acceleration in cm/s^2, applied over the physics steps of the frame it is given in. */
	Force,
	/** Vector is a change of velocity in cm/s. */
	Impulse,
	/** An acceleration away from Origin over the steps of the frame: Strength cm/s^2 at the origin, falling in a straight line to none at Radius. */
	RadialForce,
	/** A change of velocity away from Origin: Strength cm/s at the origin, falling in a straight line to none at Radius. */
	RadialImpulse,
	/** Vector is an angular acceleration in degrees per second squared, applied over the steps of the frame. */
	Torque,
	/** Vector is a change of angular velocity in degrees per second. */
	AngularImpulse,
};

struct FNetPhysBodyPush
{
	ENetPhysBodyPush Kind = ENetPhysBodyPush::Impulse;
	FVector Vector = FVector::ZeroVector;
	FVector Origin = FVector::ZeroVector;
	float Radius = 0.0f;
	float Strength = 0.0f;
};

/** How a body is moved to another place on the server. */
enum class ENetPhysTeleport : uint8
{
	/** A move the physics is told is a teleport, velocity kept. */
	TeleportPhysics,
	/** A move the physics is told is a teleport, velocity reset. */
	ResetPhysics,
	/** A move of the physics body with no teleport flag. */
	Unflagged,
};

/** What physics replication last did with a body's target in one client world. */
struct FNetPhysBodyStatus
{
	bool bHasReplicationTarget = false;
	EPhysicsReplicationMode RequestedMode = EPhysicsReplicationMode::Default;
	EPhysicsReplicationMode EffectiveMode = EPhysicsReplicationMode::Default;
	EPhysicsReplicationFallbackReason FallbackReason = EPhysicsReplicationFallbackReason::None;
	EPhysicsReplicationTargetResult LastResult = EPhysicsReplicationTargetResult::Applied;
};

/** What a body's status was over the fixture ticks since the summaries were last reset: the status API holds the last value only, so the fixture polls it. */
struct FNetPhysBodyStatusSummary
{
	int32 NumPolls = 0;
	int32 NumPollsWithTarget = 0;
	/** One bit per value seen while the body had a target: 1 << the enum value, with replication mode None as bit 3. */
	uint32 EffectiveModesSeen = 0;
	uint32 FallbackReasonsSeen = 0;
	uint32 ResultsSeen = 0;
	FNetPhysBodyStatus Last;

	static uint32 GetModeBit(EPhysicsReplicationMode Mode)
	{
		return Mode == EPhysicsReplicationMode::None ? (1u << 3) : (1u << static_cast<uint32>(Mode));
	}

	bool HasSeenResult(EPhysicsReplicationTargetResult Result) const
	{
		return (ResultsSeen & (1u << static_cast<uint32>(Result))) != 0;
	}

	bool HasSeenFallbackReason(EPhysicsReplicationFallbackReason Reason) const
	{
		return (FallbackReasonsSeen & (1u << static_cast<uint32>(Reason))) != 0;
	}
};

/** The replicated movement a client last received for a body. */
struct FNetPhysReceivedMovement
{
	int32 ServerFrame = 0;
	FVector Location = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	FVector LinearVelocity = FVector::ZeroVector;
	/** The 3-bit teleport sequence the state carries. */
	uint8 TeleportSeq = 0;
	/** True when the state is of a simulated body. */
	bool bRepPhysics = false;
	/** True when the state says the body sleeps. */
	bool bSleeping = false;
};

/** How a pawn comes by its network physics component. */
enum class ENetPhysPawnComponent : uint8
{
	/** A default subobject of the pawn's drive. */
	DefaultSubobject,
	/** The drive adds it when it initializes: a new object with a stable name, net addressable, replicated, registered. */
	AddedAtInitialize,
	/** The pawn has none until a case adds one with a pawn operation. */
	None,
};

/** How a pawn is built. The data model, the component and the registration are fixed when the pawn spawns: every machine's copy knows them before its components initialize. */
struct FNetPhysPawnParams
{
	/** Networked actions: off unless a case turns them on. */
	FNetPhysPawnActionParams Actions;
	/** Of the body's centre. */
	FVector Location = FVector::ZeroVector;
	/** The client whose player possesses the pawn when it spawns; INDEX_NONE: nobody does. */
	int32 OwnerClient = 0;
	ENetPhysPawnModel Model = ENetPhysPawnModel::Legacy;
	ENetPhysPawnComponent Component = ENetPhysPawnComponent::DefaultSubobject;
	/** When the drive registers its data types; None leaves it to a pawn operation, which then comes after the component began play. */
	ENetPhysDriveRegistration Registration = ENetPhysDriveRegistration::AtInitialize;
	/** True: the three compare flags below are set on the network physics component of every machine's copy before it begins play; false: it keeps what the console variables gave it. */
	bool bSetCompareFlags = false;
	bool bCompareInput = false;
	bool bCompareState = false;
	bool bCompareStateIncludeSimProxies = false;
	/** True: the server drives the pawn itself; its network physics component relays local inputs on the server from the spawn on. */
	bool bServerRelaysLocalInputs = false;
	/** False (with a default subobject registered at initialize): the component is left without the explicit net addressable flag the pawn otherwise sets on it. */
	bool bSetNetAddressable = true;
	/** True (a pawn with a default subobject registered at initialize): the pawn carries a network physics settings component on every machine, whose data asset holds Settings. */
	bool bHasSettings = false;
	FNetPhysPawnSettings Settings;
	/** True: every validation of a legacy input on the server logs a ValidateInput row; the payload model logs them without being asked. */
	bool bLogLegacyValidation = false;
	/** Above 0: the server's validation clamps each axis of a received move input to this size and replaces a value that is not finite by 0. */
	float ValidationClamp = 0.0f;
	/** True (payload model): the server's drive registers a game thread half of its consumer too, which validates as the physics thread half does. */
	bool bRegisterExternalHandler = false;
	/** False: an actor that is no pawn carries the body and the drive, as a default subobject registered when it initializes. Nothing possesses it: it is owned by OwnerBody when that is valid, else by the player controller of OwnerClient. */
	bool bIsPawn = true;
	FNetPhysBodyId OwnerBody;
	/** How often the server considers the pawn for replication, per second. */
	float NetUpdateFrequency = 100.0f;
	/** True (with a default subobject registered at initialize): the pawn carries a second simulated body with a drive and a network physics component of its own; GetPawnSecondBody names it. */
	bool bHasSecondBody = false;
	/** True (a legacy pawn with a default subobject registered at initialize): the pawn carries a network physics settings component whose data asset overrides the flow switches as FlowFlags say. */
	bool bHasFlowFlags = false;
	FNetPhysPawnFlowFlags FlowFlags;
	/** True: the pawn replicates its movement with two decimals and short rotation components, as a pawn that opts into per-step quantization does. */
	bool bRaiseQuantization = false;
};

/** Something a case does to a pawn's network physics component or its drive in one world. */
enum class ENetPhysPawnOperation : uint8
{
	/** SetIsRelayingLocalInputs(true): the component is locally controlled in that world whoever possesses the pawn. */
	StartRelayingLocalInputs,
	StopRelayingLocalInputs,
	StopRelayingLocalInputsDeferred,
	/** UnregisterComponent, then RegisterComponent. */
	ReregisterComponent,
	RemoveDataHistory,
	AddDataHistory,
	/** Registers the data types of one model now, whatever the pawn was built with. */
	RegisterLegacyData,
	RegisterPayloadData,
	/** Adds a network physics component the way a consumer does at runtime, with no data registered. */
	AddComponent,
	/** As AddComponent, with the data types registered before the component registers: before it has a physics thread half. */
	AddComponentWithLegacyData,
	AddComponentWithPayloadData,
	/** Registers a second pair of legacy types. */
	RegisterOtherLegacyData,
	/** Plants a fault: the drive writes its game thread input in that world whoever controls the pawn. */
	FaultFeedInputOnEveryRole,
	/** Plants a fault: the drive's physics thread half takes the game thread's input in resimulated steps too. */
	FaultReadInputInResim,
	/** Legacy model: the drive of that world flags the inputs and states it builds on every fourth server frame as important. */
	FlagEveryFourthFrameImportant,
};

/** What a pawn's network physics component and drive are in one world. The physics thread values are read between steps. */
struct FNetPhysPawnStatus
{
	bool bExists = false;
	bool bHasComponent = false;
	bool bHasPhysicsThreadHalf = false;
	bool bIsLocallyControlled = false;
	bool bIsRelayingLocalInputs = false;
	/** What the physics thread half was last told: stale when the game thread stopped telling it. */
	bool bPhysicsThreadIsLocallyControlled = false;
	bool bPhysicsThreadIsServer = false;
	ENetRole PhysicsThreadNetRole = ROLE_None;
	EPhysicsReplicationMode PhysicsThreadMode = EPhysicsReplicationMode::Default;
	/** The local role of the pawn in that world, as the game thread has it now. */
	ENetRole LocalRole = ROLE_None;
	bool bHasInputHistory = false;
	bool bHasStateHistory = false;
	int32 InputHistorySize = 0;
	/** Which input history object the physics thread half holds: changes when a registration replaces it. */
	uint64 InputHistoryId = 0;
	int32 NumCallbackRows = 0;
	int32 NumCallbacksAfterShutdown = 0;
	/** What the replicated properties of the component hold in that world, read by reflection: the transport that delivered. */
	bool bHoldsLegacyStates = false;
	bool bHoldsLegacyRemoteInputs = false;
	int32 NumStateCollectionElements = 0;
	int32 NumRemoteInputCollectionElements = 0;
};

/** A replicated property or call parameter of the pawn's network physics component that carries its inputs or states. */
enum class ENetPhysPawnChannel : uint8
{
	/** Legacy model: the state property every client gets. */
	LegacyStates,
	/** Legacy model: the input property the clients that do not own the pawn get. */
	LegacyRemoteInputs,
	/** Legacy model: the input property the owner alone gets, for the inputs the server altered. */
	LegacyOwnerInputs,
	/** Legacy model: the parameter of the input call the owner last made to the server. */
	LegacyClientInputs,
	/** Legacy model: the parameter of the last reliable call with important inputs. */
	LegacyImportantInputs,
	/** Legacy model: the parameter of the last reliable call with important states. */
	LegacyImportantStates,
	/** Legacy model: the delta source properties every client gets. */
	LegacyDeltaSourceInput,
	LegacyDeltaSourceState,
	/** Payload model: the state collection every client gets. */
	StateCollection,
	/** Payload model: the input collection the clients that do not own the pawn get. */
	RemoteInputCollection,
	/** Payload model: the input collection the owner alone gets, which the owner also fills for its input call to the server. */
	OwnerInputCollection,
};

/** One entry a channel holds: the server frame it is stamped with, and the move along X of an input or the charge of a state. */
struct FNetPhysChannelEntry
{
	int32 ServerFrame = 0;
	float Value = 0.0f;
};

/** What the transport of a pawn's network physics component is in one world, beyond the entries of its channels. */
struct FNetPhysPawnTransportStatus
{
	bool bHasComponent = false;
	/** The ring index the delta source this world last sent or received is stored at. */
	int32 DeltaSourceInputIndex = INDEX_NONE;
	int32 DeltaSourceStateIndex = INDEX_NONE;
	/** How many inputs the owner sends per call, as this world's copy of the component holds the number. */
	int32 InputsToNetworkOwner = 0;
	/** Server: the snapshot replicator carries the component's states and remote inputs in place of its own properties. */
	bool bIsInSnapshot = false;
};

/** A body as the game thread of one world shows it: the interpolated pose with the post-resimulation error offset applied. */
struct FNetPhysRenderedPose
{
	FVector Position = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	/** The post-resimulation position error still to decay, at the start and at the end of the physics tick being shown; zero without one. */
	FVector ErrorOffsetAtTickStart = FVector::ZeroVector;
	FVector ErrorOffsetAtTickEnd = FVector::ZeroVector;
	/** The angle of the rotation error still to decay at the end of the tick, in degrees. */
	double ErrorAngleAtTickEnd = 0.0;
	bool bIsErrorSmoothing = false;
};

class IHost
{
public:
	virtual ~IHost() = default;

	virtual FName GetName() const = 0;
	virtual ENetPhysHostCapability GetCapabilities() const = 0;

	/** Called before the worlds exist: the host sets what it needs process-wide and may ask the driver for a call between the server world and the first client. */
	virtual void PrepareWorlds(FNetPhysWorldOptions& WorldOptions)
	{
	}

	/** Called once the fixture's worlds exist and its clients are connected. */
	virtual void Initialize(FNetPhysFixture& Fixture) = 0;

	/** Called before every fixture frame: a host finishes there what it could not do when a body was spawned. */
	virtual void OnBeforeFrame()
	{
	}

	/** Destroys what the host spawned; called before the worlds are destroyed. */
	virtual void Shutdown() = 0;

	/** Called after the worlds are destroyed: the host puts back what PrepareWorlds set. */
	virtual void OnWorldsDestroyed()
	{
	}

	/** A static box floor whose top face is at TopZ, replicated to every client. */
	virtual void SpawnFloor(float TopZ) = 0;

	/** Spawns a simulated, replicated body on the server. */
	virtual FNetPhysBodyId SpawnBody(const FNetPhysBodyParams& Params) = 0;

	virtual int32 NumBodies() const = 0;

	/** Half the height of a body: how far its centre is above a floor it rests on. */
	virtual float GetBodyHalfHeight() const = 0;

	/** How far from a client's view a body spawned with bAlwaysRelevant false stays relevant to that client, in cm. */
	virtual float GetBodyRelevancyDistance() const
	{
		ReportUnsupported(TEXT("GetBodyRelevancyDistance"));
		return 0.0f;
	}

	/** The body's physics object in one world (0 the server, then the clients); null while the body is not there yet. */
	virtual Chaos::FConstPhysicsObjectHandle GetPhysicsObject(FNetPhysBodyId Body, int32 WorldIndex) const = 0;

	/** Sets the replication mode of the body on one machine only (world 0 the server, then the clients): the mode is not replicated. */
	virtual void SetBodyMode(FNetPhysBodyId Body, int32 WorldIndex, EPhysicsReplicationMode Mode) = 0;

	/** Moves the body on the server from the game thread. */
	virtual void TeleportBody(FNetPhysBodyId Body, const FVector& Location, const FQuat& Rotation, ENetPhysTeleport Teleport) = 0;

	/** Sets the body's linear velocity in one world from the game thread, in cm/s. */
	virtual void SetBodyLinearVelocity(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Velocity) = 0;

	/** Adds a velocity change to the body in one world from the game thread, in cm/s, waking it. */
	virtual void AddBodyImpulse(FNetPhysBodyId Body, int32 WorldIndex, const FVector& VelocityChange) = 0;

	/** Turns the simulation of the body on or off in one world: off, the body is kinematic. */
	virtual void SetBodySimulatePhysics(FNetPhysBodyId Body, int32 WorldIndex, bool bSimulate) = 0;

	/** Turns the collision of the body on or off in one world. */
	virtual void SetBodyCollisionEnabled(FNetPhysBodyId Body, int32 WorldIndex, bool bEnabled) = 0;

	/** Puts the body to sleep in one world from the game thread. */
	virtual void PutBodyToSleep(FNetPhysBodyId Body, int32 WorldIndex) = 0;

	/** Turns the replication of the body's movement on or off on the server. */
	virtual void SetBodyReplicatesMovement(FNetPhysBodyId Body, bool bReplicates) = 0;

	/** Destroys the body on the server; its id stays taken and its physics object is null from then on. */
	virtual void DestroyBody(FNetPhysBodyId Body) = 0;

	/** True while the body exists in that world. */
	virtual bool DoesBodyExist(FNetPhysBodyId Body, int32 WorldIndex) const = 0;

	/** False while the body has no replication status in that client world. */
	virtual bool GetStatus(FNetPhysBodyId Body, int32 ClientIndex, FNetPhysBodyStatus& OutStatus) const = 0;

	/** False while the body does not exist in that client world. */
	virtual bool GetReceivedMovement(FNetPhysBodyId Body, int32 ClientIndex, FNetPhysReceivedMovement& OutMovement) const = 0;

	/** The replicated movement the server last gathered for a body; false while the body does not exist there. */
	virtual bool GetServerMovement(FNetPhysBodyId Body, FNetPhysReceivedMovement& OutMovement) const
	{
		ReportUnsupported(TEXT("GetServerMovement"));
		return false;
	}

	/** Hands one client a state of the body the way a received replicated movement reaches physics replication there. */
	virtual void SubmitBodyTarget(FNetPhysBodyId Body, int32 ClientIndex, const FNetPhysReceivedMovement& State)
	{
		ReportUnsupported(TEXT("SubmitBodyTarget"));
	}

	/** Makes the body dormant for replication on the server, or wakes it from dormancy. */
	virtual void SetBodyDormant(FNetPhysBodyId Body, bool bDormant)
	{
		ReportUnsupported(TEXT("SetBodyDormant"));
	}

	/** Makes the body an autonomous proxy on its owner's machine, on the server, or a simulated proxy again. */
	virtual void SetBodyAutonomousProxy(FNetPhysBodyId Body, bool bAutonomous)
	{
		ReportUnsupported(TEXT("SetBodyAutonomousProxy"));
	}

	/** True once a client holds the body as its autonomous proxy. */
	virtual bool IsBodyAutonomousProxy(FNetPhysBodyId Body, int32 ClientIndex) const
	{
		ReportUnsupported(TEXT("IsBodyAutonomousProxy"));
		return false;
	}

	/** Sets, in one world, whether the body takes replicated physics state where it is an autonomous proxy. */
	virtual void SetBodyReplicatePhysicsToAutonomousProxy(FNetPhysBodyId Body, int32 WorldIndex, bool bReplicate)
	{
		ReportUnsupported(TEXT("SetBodyReplicatePhysicsToAutonomousProxy"));
	}

	/** What the game thread of one world shows of the body right now (world 0 the server, then the clients). False while the body does not exist there. */
	virtual bool GetRenderedPose(FNetPhysBodyId Body, int32 WorldIndex, FNetPhysRenderedPose& OutPose) const
	{
		ReportUnsupported(TEXT("GetRenderedPose"));
		return false;
	}

	/** Pushes the body in one world from the game thread, waking it. */
	virtual void PushBody(FNetPhysBodyId Body, int32 WorldIndex, const FNetPhysBodyPush& Push)
	{
		ReportUnsupported(TEXT("PushBody"));
	}

	/** Sets the body's angular velocity in one world from the game thread, in degrees per second. */
	virtual void SetBodyAngularVelocity(FNetPhysBodyId Body, int32 WorldIndex, const FVector& DegreesPerSecond)
	{
		ReportUnsupported(TEXT("SetBodyAngularVelocity"));
	}

	/** Makes a joint in one world and returns the index it is read by there; INDEX_NONE when it could not. */
	virtual int32 AddJoint(int32 WorldIndex, const FNetPhysJointParams& Params)
	{
		ReportUnsupported(TEXT("AddJoint"));
		return INDEX_NONE;
	}

	/** True once the joint of that index in one world broke. */
	virtual bool IsJointBroken(int32 WorldIndex, int32 JointIndex) const
	{
		ReportUnsupported(TEXT("IsJointBroken"));
		return false;
	}

	/** A static surface in the shape of a shallow bowl 20 m across whose lowest point is at Location, replicated to every client. */
	virtual void SpawnTerrain(ENetPhysTerrain Kind, const FVector& Location)
	{
		ReportUnsupported(TEXT("SpawnTerrain"));
	}

	/** How high the surface of a terrain is above its lowest point at an offset from it, in cm. */
	virtual double GetTerrainHeight(double OffsetX, double OffsetY) const
	{
		ReportUnsupported(TEXT("GetTerrainHeight"));
		return 0.0;
	}

	/** Spawns a simulated pawn in Resimulation mode on the server and gives it to a client. Its body is a body like any other. */
	virtual FNetPhysBodyId SpawnPawn(const FVector& Location, int32 OwnerClient) = 0;

	/** True once the pawn's owner controls it locally in its own world. */
	virtual bool IsPawnControlledByOwner(FNetPhysBodyId Pawn) const = 0;

	/** Sets the move input the owner feeds the pawn until it is set again. */
	virtual void SetPawnMoveInput(FNetPhysBodyId Pawn, const FVector2D& MoveInput) = 0;

	/** The callbacks the pawn's drive logged in one world (0 the server, then the clients), oldest first. */
	virtual TArray<FNetPhysPawnCallbackRow> GetPawnCallbackRows(FNetPhysBodyId Pawn, int32 WorldIndex) const = 0;

	/** How often the first-step hook of a resimulation ran for the pawn's drive in one world. */
	virtual int32 GetPawnNumFirstResimSteps(FNetPhysBodyId Pawn, int32 WorldIndex) const = 0;

	/** Spawns a simulated pawn in Resimulation mode on the server, built as Params say. An invalid id for a combination the host cannot build. */
	virtual FNetPhysBodyId SpawnPawn(const FNetPhysPawnParams& Params)
	{
		ReportUnsupported(TEXT("SpawnPawn with parameters"));
		return FNetPhysBodyId();
	}

	/** Gives the pawn to a client's player on the server; INDEX_NONE takes it from whoever has it. The owner of the pawn-owner functions follows. */
	virtual void PossessPawn(FNetPhysBodyId Pawn, int32 OwnerClient)
	{
		ReportUnsupported(TEXT("PossessPawn"));
	}

	/** In a standalone world: the world's own player possesses the pawn. */
	virtual void PossessPawnByLocalPlayer(FNetPhysBodyId Pawn)
	{
		ReportUnsupported(TEXT("PossessPawnByLocalPlayer"));
	}

	/** Sets the move input the drive of one world (0 the server, then the clients) feeds the pawn while that world controls it. */
	virtual void SetPawnMoveInputInWorld(FNetPhysBodyId Pawn, int32 WorldIndex, const FVector2D& MoveInput)
	{
		ReportUnsupported(TEXT("SetPawnMoveInputInWorld"));
	}

	virtual void ApplyPawnOperation(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysPawnOperation Operation)
	{
		ReportUnsupported(TEXT("ApplyPawnOperation"));
	}

	/** Points the pawn's network physics component at the physics object of another body in one world; the pawn's own id points it back. */
	virtual void SetPawnPhysicsObject(FNetPhysBodyId Pawn, int32 WorldIndex, FNetPhysBodyId Body)
	{
		ReportUnsupported(TEXT("SetPawnPhysicsObject"));
	}

	/** Counters of the pawn's network physics component in one world, read between steps. */
	virtual FNetPhysPawnFlowStatus GetPawnFlowStatus(FNetPhysBodyId Pawn, int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetPawnFlowStatus"));
		return FNetPhysPawnFlowStatus();
	}

	/** The entry the pawn's input history (with bStateHistory, its state history) holds for one server frame in one world, read between steps. */
	virtual FNetPhysPawnHistoryEntry GetPawnHistoryEntry(FNetPhysBodyId Pawn, int32 WorldIndex, bool bStateHistory, int32 ServerFrame) const
	{
		ReportUnsupported(TEXT("GetPawnHistoryEntry"));
		return FNetPhysPawnHistoryEntry();
	}

	/** Sets the compare flags of the pawn's network physics component in one world at runtime, through its setters. */
	virtual void SetPawnCompareFlags(FNetPhysBodyId Pawn, int32 WorldIndex, bool bCompareInput, bool bCompareState, bool bCompareStateIncludeSimProxies)
	{
		ReportUnsupported(TEXT("SetPawnCompareFlags"));
	}

	/** Whether a legacy state the pawn's drive builds in one world is compared by its charge when a server state arrives for its frame; the payload state always is. */
	virtual void SetPawnStateComparesCharge(FNetPhysBodyId Pawn, int32 WorldIndex, bool bCompares)
	{
		ReportUnsupported(TEXT("SetPawnStateComparesCharge"));
	}

	/** Sets the charge of the pawn's drive in one world before that world's next step: a custom state no other world has. */
	virtual void SetPawnCharge(FNetPhysBodyId Pawn, int32 WorldIndex, float Charge)
	{
		ReportUnsupported(TEXT("SetPawnCharge"));
	}

	/** The next input the pawn's drive builds in one world is stamped NumFrames server frames ahead of its step: what a hostile client can send. */
	virtual void StampNextPawnInputAhead(FNetPhysBodyId Pawn, int32 WorldIndex, int32 NumFrames)
	{
		ReportUnsupported(TEXT("StampNextPawnInputAhead"));
	}

	/** Destroys the pawn's drive in one world and leaves its network physics component: a consumer that goes away first. Only for a pawn whose component is added at initialize: a component created inside the drive stops replicating with it. */
	virtual void DestroyPawnDrive(FNetPhysBodyId Pawn, int32 WorldIndex)
	{
		ReportUnsupported(TEXT("DestroyPawnDrive"));
	}

	/** The counters keep their last values after the pawn is gone from that world, when the status was read there while it lived. */
	virtual FNetPhysPawnStatus GetPawnStatus(FNetPhysBodyId Pawn, int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetPawnStatus"));
		return FNetPhysPawnStatus();
	}

	/** The second body of a pawn spawned with one: a body like any other, and a pawn for every pawn operation that names a world; invalid for a pawn without one. */
	virtual FNetPhysBodyId GetPawnSecondBody(FNetPhysBodyId Pawn) const
	{
		ReportUnsupported(TEXT("GetPawnSecondBody"));
		return FNetPhysBodyId();
	}

	/** Registers the pawn's legacy data types with the network physics snapshot, or takes them out again; the host takes them out when it shuts down. */
	virtual void SetPawnSnapshotTypeRegistered(bool bRegistered, bool bReplicateMovement)
	{
		ReportUnsupported(TEXT("SetPawnSnapshotTypeRegistered"));
	}

	/** The entries a channel of the pawn's network physics component holds in one world right now, in slot order; slots never written are left out. */
	virtual TArray<FNetPhysChannelEntry> GetPawnChannelEntries(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysPawnChannel Channel) const
	{
		ReportUnsupported(TEXT("GetPawnChannelEntries"));
		return TArray<FNetPhysChannelEntry>();
	}

	/** How many entries a channel has room for in one world: what one message of it carries. */
	virtual int32 GetPawnChannelSize(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysPawnChannel Channel) const
	{
		ReportUnsupported(TEXT("GetPawnChannelSize"));
		return 0;
	}

	virtual FNetPhysPawnTransportStatus GetPawnTransportStatus(FNetPhysBodyId Pawn, int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetPawnTransportStatus"));
		return FNetPhysPawnTransportStatus();
	}

	/** Registers or unregisters the body as a focal point of the physics replication LOD in one world, through the call game code makes on the body. */
	virtual void SetBodyLodFocal(FNetPhysBodyId Body, int32 WorldIndex, bool bFocal)
	{
		ReportUnsupported(TEXT("SetBodyLodFocal"));
	}

	/** Gives the body in one world network physics settings whose data asset marks it a focal particle of the physics replication LOD: the engine then registers it while that world controls it. */
	virtual void AddBodyLodFocalSettings(FNetPhysBodyId Body, int32 WorldIndex)
	{
		ReportUnsupported(TEXT("AddBodyLodFocalSettings"));
	}

	/** Adds a force to the body in one world from the game thread, as an acceleration in cm/s^2, for the physics the game thread dispatches next. */
	virtual void AddBodyForce(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Acceleration)
	{
		ReportUnsupported(TEXT("AddBodyForce"));
	}

	/** Puts the body at a pose in one world from the game thread with no teleport flag, as game code that keyframes a body every frame does. */
	virtual void SetBodyPose(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Location, const FQuat& Rotation)
	{
		ReportUnsupported(TEXT("SetBodyPose"));
	}

	/** The game-thread object that carries the body in one world, for a system that tracks game-thread state by object; null where the host has none. */
	virtual UObject* GetBodyObject(FNetPhysBodyId Body, int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetBodyObject"));
		return nullptr;
	}

	/** Has the host spawn what it sends body commands with; a case calls it before the bodies replicate, so every machine has it when the first command is sent. */
	virtual void PrepareBodyCommands()
	{
		ReportUnsupported(TEXT("PrepareBodyCommands"));
	}

	/** The server tells every machine, itself included, to add a velocity change to its copy of the body through a solver command. Returns the command's index, INDEX_NONE when it could not be sent. */
	virtual int32 SendBodyCommand(FNetPhysBodyId Body, const FNetPhysBodyCommand& Command)
	{
		ReportUnsupported(TEXT("SendBodyCommand"));
		return INDEX_NONE;
	}

	/** The runs of every body command in one world (0 the server, then the clients), oldest first. */
	virtual TArray<FNetPhysBodyCommandRun> GetBodyCommandRuns(int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetBodyCommandRuns"));
		return TArray<FNetPhysBodyCommandRun>();
	}

	/** Starts game code in one world that runs on every fixed physics tick of the game thread and pushes the body there, with an acceleration in cm/s^2. */
	virtual void StartBodyAsyncTick(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Acceleration)
	{
		ReportUnsupported(TEXT("StartBodyAsyncTick"));
	}

	/** The fixed physics ticks the body's game code of one world ran, oldest first. */
	virtual TArray<FNetPhysAsyncTickRow> GetBodyAsyncTicks(FNetPhysBodyId Body, int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetBodyAsyncTicks"));
		return TArray<FNetPhysAsyncTickRow>();
	}

	/** Has the game thread of one world count the hit, wake and sleep events it is told about the body from now on. */
	virtual void StartCountingBodyEvents(FNetPhysBodyId Body, int32 WorldIndex)
	{
		ReportUnsupported(TEXT("StartCountingBodyEvents"));
	}

	virtual FNetPhysBodyEventCounts GetBodyEventCounts(FNetPhysBodyId Body, int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetBodyEventCounts"));
		return FNetPhysBodyEventCounts();
	}

	/** Attaches the body to another on the server, keeping its place; bWeld joins the two simulated bodies into one. */
	virtual void AttachBody(FNetPhysBodyId Body, FNetPhysBodyId Parent, bool bWeld)
	{
		ReportUnsupported(TEXT("AttachBody"));
	}

	/** Detaches the body from what it is attached to on the server, keeping its place. */
	virtual void DetachBody(FNetPhysBodyId Body)
	{
		ReportUnsupported(TEXT("DetachBody"));
	}

	/** Makes a client's player the owner of the body on the server; INDEX_NONE: nobody owns it. */
	virtual void SetBodyOwner(FNetPhysBodyId Body, int32 OwnerClient)
	{
		ReportUnsupported(TEXT("SetBodyOwner"));
	}

	/** Destroys and creates the physics state of the body in one world, which gives it another particle. */
	virtual void RecreateBodyPhysicsState(FNetPhysBodyId Body, int32 WorldIndex)
	{
		ReportUnsupported(TEXT("RecreateBodyPhysicsState"));
	}

	/** Gives the body's particle in one world a sleep policy of never (true) or of its material (false): a policy the other worlds do not share. */
	virtual void SetBodyNeverSleeps(FNetPhysBodyId Body, int32 WorldIndex, bool bNeverSleeps)
	{
		ReportUnsupported(TEXT("SetBodyNeverSleeps"));
	}

	/** Makes one enqueue of a networked action on the pawn's network physics component in one world (0 the server, then the clients). */
	virtual void EnqueuePawnAction(FNetPhysBodyId Pawn, int32 WorldIndex, const FNetPhysActionRequest& Request)
	{
		ReportUnsupported(TEXT("EnqueuePawnAction"));
	}

	/** What the pawn's action handler applied and what the network delivered to its component in one world; kept past the pawn once read while it lived. */
	virtual FNetPhysPawnActionLog GetPawnActionLog(FNetPhysBodyId Pawn, int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetPawnActionLog"));
		return FNetPhysPawnActionLog();
	}

	/** The source id the engine gives the object a request with that source would name in one world; 0 for an object the network cannot name. */
	virtual uint32 GetPawnActionSourceId(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysActionSource Source, FNetPhysBodyId SourceBody) const
	{
		ReportUnsupported(TEXT("GetPawnActionSourceId"));
		return 0;
	}

	/** Sets the pawn's action handler on its network physics component in one world, or takes it away. */
	virtual void SetPawnActionHandler(FNetPhysBodyId Pawn, int32 WorldIndex, bool bEnabled)
	{
		ReportUnsupported(TEXT("SetPawnActionHandler"));
	}

	/** On a client world: sends the server the action of Request under a made-up id and frame stamp, as a client that does not keep to the rules could. */
	virtual void SendPawnActionToServer(FNetPhysBodyId Pawn, int32 WorldIndex, const FNetPhysActionRequest& Request, uint16 ActionId, int32 ServerFrame)
	{
		ReportUnsupported(TEXT("SendPawnActionToServer"));
	}

	/** Names the body an action that kicks the other body moves in one world. */
	virtual void SetPawnActionOtherBody(FNetPhysBodyId Pawn, int32 WorldIndex, FNetPhysBodyId Body)
	{
		ReportUnsupported(TEXT("SetPawnActionOtherBody"));
	}

	/** Applies a radial force field for one physics step in one world from the game thread, as game code does with a field system component: every dynamic body is pushed away from Center with a force of Magnitude. */
	virtual void ApplyRadialForceField(int32 WorldIndex, const FVector& Center, float Magnitude)
	{
		ReportUnsupported(TEXT("ApplyRadialForceField"));
	}

	/** Spawns a kinematic platform on the server, replicated to every client and moved as Params say: a body like any other, recorded in every world. */
	virtual FNetPhysBodyId SpawnPlatform(const FNetPhysPlatformParams& Params)
	{
		ReportUnsupported(TEXT("SpawnPlatform"));
		return FNetPhysBodyId();
	}

	/** The server puts the body at Location with its velocities reset and tells every client through a replicated property; each client does the same to its copy on its game thread when the property arrives. */
	virtual void RespawnBodyByNotify(FNetPhysBodyId Body, const FVector& Location)
	{
		ReportUnsupported(TEXT("RespawnBodyByNotify"));
	}

	/** How many respawn orders the game thread of one world (0 the server, then the clients) carried out. */
	virtual int32 GetNumRespawnsByNotify(int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetNumRespawnsByNotify"));
		return 0;
	}

	/** Spawns a replicated geometry collection on the server: cubes in a row under one cluster, with the collection's own replication on. An invalid id when it could not be built. */
	virtual FNetPhysCollectionId SpawnCollection(const FNetPhysCollectionParams& Params)
	{
		ReportUnsupported(TEXT("SpawnCollection"));
		return FNetPhysCollectionId();
	}

	/** What the game thread of one world (0 the server, then the clients) shows of a collection right now; bExists false while it is not there. */
	virtual FNetPhysCollectionState GetCollectionState(FNetPhysCollectionId Collection, int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetCollectionState"));
		return FNetPhysCollectionState();
	}

	/** What the physics thread of one world has of the cluster a collection was built as; read between two ticks. */
	virtual FNetPhysCollectionPhysicsState GetCollectionPhysicsState(FNetPhysCollectionId Collection, int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetCollectionPhysicsState"));
		return FNetPhysCollectionPhysicsState();
	}

	/** Applies an external strain to the pieces of a collection whose centre is within Radius of Location, in one world from the game thread; the piece nearest to Location always takes it. */
	virtual void ApplyCollectionStrain(FNetPhysCollectionId Collection, int32 WorldIndex, const FVector& Location, float Radius, float Strain)
	{
		ReportUnsupported(TEXT("ApplyCollectionStrain"));
	}

	/** Adds a linear velocity in cm/s to one piece of a collection in one world from the game thread; INDEX_NONE: to the unbroken cluster as a whole. */
	virtual void ApplyCollectionLinearVelocity(FNetPhysCollectionId Collection, int32 WorldIndex, int32 PieceIndex, const FVector& Velocity)
	{
		ReportUnsupported(TEXT("ApplyCollectionLinearVelocity"));
	}

	/** Adds an angular velocity in degrees per second to one piece of a collection in one world from the game thread; INDEX_NONE: to the unbroken cluster as a whole. */
	virtual void ApplyCollectionAngularVelocity(FNetPhysCollectionId Collection, int32 WorldIndex, int32 PieceIndex, const FVector& DegreesPerSecond)
	{
		ReportUnsupported(TEXT("ApplyCollectionAngularVelocity"));
	}

	/** Applies a physics field to a collection for one physics step in one world from the game thread. */
	virtual void ApplyCollectionField(FNetPhysCollectionId Collection, int32 WorldIndex, const FNetPhysCollectionField& Field)
	{
		ReportUnsupported(TEXT("ApplyCollectionField"));
	}

	/** Has the game thread of one world count the break events it is told about the joint of that index there, from now on. */
	virtual void StartCountingJointBreaks(int32 WorldIndex, int32 JointIndex)
	{
		ReportUnsupported(TEXT("StartCountingJointBreaks"));
	}

	virtual int32 GetNumJointBreakEvents(int32 WorldIndex, int32 JointIndex) const
	{
		ReportUnsupported(TEXT("GetNumJointBreakEvents"));
		return 0;
	}

	/** Gives the actions of one tag of a pawn an effect in one world, on top of what the pawn's action handler does with them. */
	virtual void SetPawnActionEffect(FNetPhysBodyId Pawn, int32 WorldIndex, const FNetPhysActionEffect& Effect)
	{
		ReportUnsupported(TEXT("SetPawnActionEffect"));
	}

	/** Destroys a joint in one world. */
	virtual void RemoveJoint(int32 WorldIndex, int32 JointIndex)
	{
		ReportUnsupported(TEXT("RemoveJoint"));
	}

	/** Adds a force volume to every world; it pushes the bodies the host has now. */
	virtual void AddForceVolume(const FNetPhysForceVolumeParams& Params)
	{
		ReportUnsupported(TEXT("AddForceVolume"));
	}

	/** The server has a platform driven by the server frame start its motion on a server frame and tells every client through a replicated property. */
	virtual void StartPlatform(FNetPhysBodyId Platform, int32 StartServerFrame)
	{
		ReportUnsupported(TEXT("StartPlatform"));
	}

	/** Has the host spawn what one client sends the server impulses through; a case calls it before the bodies replicate, so the client has it when it sends the first. */
	virtual void PrepareClientImpulses(int32 ClientIndex)
	{
		ReportUnsupported(TEXT("PrepareClientImpulses"));
	}

	/** A client adds a velocity change to its copy of the body on the step it runs next and asks the server, by a reliable call, for the same on the server frame of that step. Returns the impulse's index, INDEX_NONE when it could not be sent. */
	virtual int32 SendClientImpulse(int32 ClientIndex, FNetPhysBodyId Body, const FVector& VelocityChange)
	{
		ReportUnsupported(TEXT("SendClientImpulse"));
		return INDEX_NONE;
	}

	/** The runs of every impulse a client sent, in one world (0 the server, then the clients), oldest first. */
	virtual TArray<FNetPhysClientImpulseRun> GetClientImpulseRuns(int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetClientImpulseRuns"));
		return TArray<FNetPhysClientImpulseRun>();
	}

	/** Spawns a replicated cluster union with no child on the server: a body like any other, recorded in every world, whose physics object is the union's own particle. */
	virtual FNetPhysBodyId SpawnClusterUnion(const FNetPhysClusterUnionParams& Params)
	{
		ReportUnsupported(TEXT("SpawnClusterUnion"));
		return FNetPhysBodyId();
	}

	/** Adds a body to a cluster union as its child in one world from the game thread (world 0 the server, whose union tells the clients); the child keeps its place. */
	virtual void AddClusterUnionChild(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysBodyId Child)
	{
		ReportUnsupported(TEXT("AddClusterUnionChild"));
	}

	/** Takes a child out of a cluster union in one world from the game thread. */
	virtual void RemoveClusterUnionChild(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysBodyId Child)
	{
		ReportUnsupported(TEXT("RemoveClusterUnionChild"));
	}

	/** What the game thread of one world (0 the server, then the clients) shows of a cluster union right now; bExists false while it is not there. */
	virtual FNetPhysClusterUnionState GetClusterUnionState(FNetPhysBodyId Union, int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetClusterUnionState"));
		return FNetPhysClusterUnionState();
	}

	/** Adds a geometry collection to a cluster union as its child in one world from the game thread (world 0 the server, whose union tells the clients); the collection keeps its place. */
	virtual void AddClusterUnionCollection(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysCollectionId Collection)
	{
		ReportUnsupported(TEXT("AddClusterUnionCollection"));
	}

	/** Takes a geometry collection out of a cluster union in one world from the game thread. */
	virtual void RemoveClusterUnionCollection(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysCollectionId Collection)
	{
		ReportUnsupported(TEXT("RemoveClusterUnionCollection"));
	}

	/** Sets what a cluster union's particle is in one world from the game thread, as game code does on the component: dynamic, asleep or kinematic. */
	virtual void SetClusterUnionRigidState(FNetPhysBodyId Union, int32 WorldIndex, ENetPhysRigidState RigidState)
	{
		ReportUnsupported(TEXT("SetClusterUnionRigidState"));
	}

	/** Spawns a replicated character on the engine's character movement component on the server and gives it to a client. Its capsule is a body like any other: kinematic, recorded in every world. */
	virtual FNetPhysBodyId SpawnCharacter(const FNetPhysCharacterParams& Params)
	{
		ReportUnsupported(TEXT("SpawnCharacter"));
		return FNetPhysBodyId();
	}

	/** Sets the direction the character's owner walks it in until it is set again: along the world X and Y axes, at most 1 long. */
	virtual void SetCharacterMoveInput(FNetPhysBodyId Character, const FVector2D& MoveInput)
	{
		ReportUnsupported(TEXT("SetCharacterMoveInput"));
	}

	/** What the game thread of one world (0 the server, then the clients) shows of a character right now; bExists false while it is not there. */
	virtual FNetPhysCharacterState GetCharacterState(FNetPhysBodyId Character, int32 WorldIndex) const
	{
		ReportUnsupported(TEXT("GetCharacterState"));
		return FNetPhysCharacterState();
	}

	/** The character's owner applies a timestamped physics action of its movement component to a body. Returns the server frame the owner stamps it with, INDEX_NONE when it could not. */
	virtual int32 ApplyCharacterAction(FNetPhysBodyId Character, FNetPhysBodyId Body, const FNetPhysCharacterAction& Action)
	{
		ReportUnsupported(TEXT("ApplyCharacterAction"));
		return INDEX_NONE;
	}

	/** Spawns an actor of a class another test module brings on the server and gives it to a client's player when it is a pawn. Its root primitive is a body like any other, and GetBodyObject gives the actor of each world. */
	virtual FNetPhysBodyId SpawnBodyOfClass(const FNetPhysActorBodyParams& Params)
	{
		ReportUnsupported(TEXT("SpawnBodyOfClass"));
		return FNetPhysBodyId();
	}

protected:
	/** Logs an error naming the host and the operation it cannot do, which fails the running case: the default body of an operation a host may lack. */
	NETPHYSICSTESTKIT_API void ReportUnsupported(const TCHAR* Operation) const;
};

/** The hosts a spec defines its cases for. A host registers when its module starts and unregisters when it shuts down. */
class FNetPhysHostRegistry
{
public:
	NETPHYSICSTESTKIT_API static FNetPhysHostRegistry& Get();

	NETPHYSICSTESTKIT_API void Register(FName Name, ENetPhysHostCapability Capabilities, TFunction<TUniquePtr<IHost>()> Factory);
	NETPHYSICSTESTKIT_API void Unregister(FName Name);

	/** In registration order. */
	NETPHYSICSTESTKIT_API TArray<FName> GetNames() const;
	NETPHYSICSTESTKIT_API ENetPhysHostCapability GetCapabilities(FName Name) const;

	/** Null for a name that is not registered. */
	NETPHYSICSTESTKIT_API TUniquePtr<IHost> Create(FName Name) const;

	uint32 GetGeneration() const
	{
		return Generation;
	}

private:
	struct FEntry
	{
		FName Name;
		ENetPhysHostCapability Capabilities = ENetPhysHostCapability::None;
		TFunction<TUniquePtr<IHost>()> Factory;
	};

	TArray<FEntry> Entries;
	uint32 Generation = 0;
};

/** The name of the kit's own host: an actor with a simulated primitive root and replicated movement. */
NETPHYSICSTESTKIT_API FName GetActorHostName();

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
