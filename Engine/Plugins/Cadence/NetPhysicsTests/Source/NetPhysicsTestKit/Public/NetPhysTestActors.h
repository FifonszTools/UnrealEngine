// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Engine/EngineTypes.h"
#include "GameFramework/Actor.h"
#include "Components/PrimitiveComponent.h"
#include "Math/Vector.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysTestActors.generated.h"

class UBoxComponent;
class UPhysicalMaterial;
class USkeletalMeshComponent;
class UStaticMeshComponent;

/** Which of the engine's basic shapes is the mesh of a test body whose root is a static mesh. */
UENUM()
enum class ENetPhysTestMeshShape : uint8
{
	Cylinder,
	Cone,
};

/** How a test body is built, set on the server before the body finishes spawning and applied by every machine when the body begins play. */
USTRUCT()
struct FNetPhysTestBodySetup
{
	GENERATED_BODY()

	/** The engine does not replicate an actor's physics replication mode, so the body does. */
	UPROPERTY()
	EPhysicsReplicationMode Mode = EPhysicsReplicationMode::Resimulation;

	UPROPERTY()
	bool bEnableGravity = true;

	UPROPERTY()
	bool bAllowSleep = false;

	UPROPERTY()
	bool bSimulatePhysics = true;

	UPROPERTY()
	bool bUseCCD = false;

	UPROPERTY()
	FVector HalfExtent = FVector(50.0);

	UPROPERTY()
	float MassKg = 100.0f;

	UPROPERTY()
	float LinearDamping = 0.01f;

	UPROPERTY()
	float AngularDamping = 0.0f;

	UPROPERTY()
	EVectorQuantization LocationQuantization = EVectorQuantization::RoundWholeNumber;

	UPROPERTY()
	EVectorQuantization VelocityQuantization = EVectorQuantization::RoundWholeNumber;

	UPROPERTY()
	ERotatorQuantization RotationQuantization = ERotatorQuantization::ByteComponents;

	/** True: the body gets a network physics settings component whose data asset holds the six values below. */
	UPROPERTY()
	bool bHasSettings = false;

	UPROPERTY()
	bool bOverrideSimProxyRepMode = false;

	UPROPERTY()
	EPhysicsReplicationMode SimProxyRepMode = EPhysicsReplicationMode::PredictiveInterpolation;

	UPROPERTY()
	bool bOverrideResimulationErrorPositionThreshold = false;

	UPROPERTY()
	float ResimulationErrorPositionThreshold = 10.0f;

	UPROPERTY()
	bool bOverrideResimErrorInterpolationSettings = false;

	UPROPERTY()
	float ResimErrorCorrectionDuration = 0.3f;

	UPROPERTY()
	ENetPhysTestMeshShape MeshShape = ENetPhysTestMeshShape::Cylinder;

	/** True: the body's surface gets a physical material of its own with the two values below. */
	UPROPERTY()
	bool bHasMaterial = false;

	UPROPERTY()
	float Friction = 0.7f;

	UPROPERTY()
	float Restitution = 0.3f;

	/** A physical material with the friction and restitution above; the body instance it is set on keeps it alive. */
	NETPHYSICSTESTKIT_API UPhysicalMaterial* MakeMaterial(UObject* Outer) const;

	/** True when a field that the physics state is built from differs from what the body's constructor set. */
	bool NeedsPhysicsStateRebuilt() const;
};

/** A replicated actor whose root is one simulated box: the body of the Actor host. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestBody : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestBody();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void BeginPlay() override;

	UBoxComponent* GetBox() const
	{
		return Box;
	}

	static constexpr float HalfExtent = 50.0f;
	static constexpr float MassKg = 100.0f;

	UPROPERTY(Replicated)
	FNetPhysTestBodySetup Setup;

private:
	/** Gives the body a network physics settings component whose data asset holds the settings of Setup. */
	void AddSettingsComponent();

	UPROPERTY()
	TObjectPtr<UBoxComponent> Box;
};

/** A replicated actor whose root is one simulated static mesh of the engine's basic shapes: the body of the Actor host for a shape that is a mesh. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestMeshBody : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestMeshBody();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void BeginPlay() override;

	UStaticMeshComponent* GetMesh() const
	{
		return Mesh;
	}

	UPROPERTY(Replicated)
	FNetPhysTestBodySetup Setup;

private:
	UPROPERTY()
	TObjectPtr<UStaticMeshComponent> Mesh;
};

/** A replicated actor whose root is a skeletal mesh of the engine's content with its physics asset, every body simulated: the ragdoll of the Actor host. The root body is the one replicated. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestRagdollBody : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestRagdollBody();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void BeginPlay() override;

	USkeletalMeshComponent* GetMesh() const
	{
		return Mesh;
	}

	UPROPERTY(Replicated)
	FNetPhysTestBodySetup Setup;

private:
	UPROPERTY()
	TObjectPtr<USkeletalMeshComponent> Mesh;
};

/** What the surface of a test terrain is made of. */
UENUM()
enum class ENetPhysTestTerrainKind : uint8
{
	TriangleMesh,
	HeightField,
};

/** A static primitive whose collision is a height field in the shape of the test terrain: what a landscape collides with, made without a landscape. */
UCLASS()
class NETPHYSICSTESTKIT_API UNetPhysTestHeightFieldComponent : public UPrimitiveComponent
{
	GENERATED_BODY()

protected:
	virtual void OnCreatePhysicsState() override;
	virtual void OnDestroyPhysicsState() override;
};

/** A static surface in the shape of a shallow bowl, replicated so every client builds the same one. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestTerrain : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestTerrain();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void BeginPlay() override;

	/** How high the surface is above the terrain's location at an offset from it, in cm. */
	static double GetSurfaceHeight(double OffsetX, double OffsetY);

	static constexpr int32 NumCellsPerSide = 20;
	static constexpr double CellSize = 100.0;

	UPROPERTY(Replicated)
	ENetPhysTestTerrainKind Kind = ENetPhysTestTerrainKind::TriangleMesh;

private:
	void BuildTriangleMesh();

	UPROPERTY()
	TObjectPtr<USceneComponent> Root;

	UPROPERTY()
	TObjectPtr<UPrimitiveComponent> Surface;
};

/** A box body that is relevant to a client only within RelevancyDistance of its view: the replication system decides that by class. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestDistanceRelevantBody : public ANetPhysTestBody
{
	GENERATED_BODY()

public:
	ANetPhysTestDistanceRelevantBody();

	static constexpr float RelevancyDistance = 5000.0f;
};

/** A static box the bodies of a case rest on, replicated so every client has the same floor. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestFloor : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestFloor();

	static constexpr float HalfThickness = 50.0f;

private:
	UPROPERTY()
	TObjectPtr<UBoxComponent> Box;
};
