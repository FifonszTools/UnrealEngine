// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestActors.h"

#include "Components/BoxComponent.h"
#include "Chaos/HeightField.h"
#include "Chaos/ImplicitObjectTransformed.h"
#include "Chaos/ParticleHandle.h"
#include "Components/DynamicMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "Engine/CollisionProfile.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Engine/ReplicatedState.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Net/UnrealNetwork.h"
#include "NetPhysTestLog.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "Physics/PhysicsFiltering.h"
#include "Physics/PhysicsInterfaceCore.h"
#include "Physics/PhysicsInterfaceScene.h"
#include "Physics/PhysicsInterfaceUtils.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "PhysicsPublic.h"
#include "Physics/NetworkPhysicsSettingsComponent.h"
#include "Physics/PhysicsReplicationQuantization.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestActors)

UPhysicalMaterial* FNetPhysTestBodySetup::MakeMaterial(UObject* Outer) const
{
	UPhysicalMaterial* Material = NewObject<UPhysicalMaterial>(Outer);
	Material->Friction = Friction;
	Material->StaticFriction = Friction;
	Material->Restitution = Restitution;
	return Material;
}

bool FNetPhysTestBodySetup::NeedsPhysicsStateRebuilt() const
{
	const FNetPhysTestBodySetup Defaults;
	return bAllowSleep != Defaults.bAllowSleep || bUseCCD != Defaults.bUseCCD || !HalfExtent.Equals(Defaults.HalfExtent) || MassKg != Defaults.MassKg;
}

ANetPhysTestBody::ANetPhysTestBody()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);

	Box = CreateDefaultSubobject<UBoxComponent>(TEXT("Box"));
	RootComponent = Box;
	Box->InitBoxExtent(FVector(HalfExtent));
	Box->BodyInstance.SetMassOverride(MassKg, true);
	Box->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	Box->SetSimulatePhysics(true);
	/** A body that falls asleep in one world and not in another would differ for a reason most cases are not about, so sleeping is something a case asks for. */
	Box->BodyInstance.SleepFamily = ESleepFamily::Custom;
	Box->BodyInstance.CustomSleepThresholdMultiplier = 0.0f;
}

void ANetPhysTestBody::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestBody, Setup);
}

void ANetPhysTestBody::BeginPlay()
{
	Super::BeginPlay();
	SetPhysicsReplicationMode(Setup.Mode);

	FRepMovement& Movement = GetReplicatedMovement_Mutable();
	Movement.LocationQuantizationLevel = Setup.LocationQuantization;
	Movement.VelocityQuantizationLevel = Setup.VelocityQuantization;
	Movement.RotationQuantizationLevel = Setup.RotationQuantization;

	if (Setup.NeedsPhysicsStateRebuilt())
	{
		Box->SetBoxExtent(Setup.HalfExtent, /*bUpdateOverlaps*/ false);
		Box->BodyInstance.SetMassOverride(Setup.MassKg, true);
		Box->BodyInstance.bUseCCD = Setup.bUseCCD;
		Box->BodyInstance.SleepFamily = Setup.bAllowSleep ? ESleepFamily::Normal : ESleepFamily::Custom;
		Box->BodyInstance.CustomSleepThresholdMultiplier = Setup.bAllowSleep ? 1.0f : 0.0f;
		Box->RecreatePhysicsState();
	}
	else
	{
		/** The engine registers a body for per-step quantization when its physics state is created, which was before the body knew its levels. */
		UE::PhysicsReplicationQuantization::NotifyComponentPhysicsState(Box, /*bRegister*/ true);
	}
	Box->SetEnableGravity(Setup.bEnableGravity);
	Box->SetLinearDamping(Setup.LinearDamping);
	Box->SetAngularDamping(Setup.AngularDamping);
	if (Setup.bHasMaterial)
	{
		Box->SetPhysMaterialOverride(Setup.MakeMaterial(this));
	}
	if (!Setup.bSimulatePhysics)
	{
		Box->SetSimulatePhysics(false);
	}
	if (Setup.bHasSettings)
	{
		/** After the root has its physics object, which the component hands its settings to the physics thread with. */
		AddSettingsComponent();
	}
}

namespace UE::NetPhysics::Tests::Private
{
	/** A struct member of a settings struct, found by name: the engine's settings structs cannot be built outside their module, so the asset is filled in through its properties. */
	static void* FindStructMember(const UStruct* Struct, void* Container, const TCHAR* Name, const UStruct*& OutMemberStruct)
	{
		const FStructProperty* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FStructProperty>(Struct, Name) : nullptr;
		OutMemberStruct = Property ? Property->Struct.Get() : nullptr;
		return Property ? Property->ContainerPtrToValuePtr<void>(Container) : nullptr;
	}

	static bool SetBoolMember(const UStruct* Struct, void* Container, const TCHAR* Name, bool bValue)
	{
		const FBoolProperty* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FBoolProperty>(Struct, Name) : nullptr;
		if (Property != nullptr)
		{
			Property->SetPropertyValue_InContainer(Container, bValue);
		}
		return Property != nullptr;
	}

	static bool SetFloatMember(const UStruct* Struct, void* Container, const TCHAR* Name, float Value)
	{
		const FFloatProperty* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FFloatProperty>(Struct, Name) : nullptr;
		if (Property != nullptr)
		{
			Property->SetPropertyValue_InContainer(Container, Value);
		}
		return Property != nullptr;
	}

	static bool SetEnumMember(const UStruct* Struct, void* Container, const TCHAR* Name, int64 Value)
	{
		const FEnumProperty* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FEnumProperty>(Struct, Name) : nullptr;
		if (Property != nullptr)
		{
			Property->GetUnderlyingProperty()->SetIntPropertyValue(Property->ContainerPtrToValuePtr<void>(Container), Value);
		}
		return Property != nullptr;
	}
}

void ANetPhysTestBody::AddSettingsComponent()
{
	using namespace UE::NetPhysics::Tests::Private;

	UNetworkPhysicsSettingsDataAsset* Asset = NewObject<UNetworkPhysicsSettingsDataAsset>(this);
	const UStruct* SettingsStruct = nullptr;
	const UStruct* GeneralStruct = nullptr;
	const UStruct* ResimulationStruct = nullptr;
	const UStruct* ErrorCorrectionStruct = nullptr;
	void* Settings = FindStructMember(UNetworkPhysicsSettingsDataAsset::StaticClass(), Asset, TEXT("Settings"), SettingsStruct);
	void* General = FindStructMember(SettingsStruct, Settings, TEXT("GeneralSettings"), GeneralStruct);
	void* Resimulation = FindStructMember(SettingsStruct, Settings, TEXT("ResimulationSettings"), ResimulationStruct);
	void* ErrorCorrection = FindStructMember(ResimulationStruct, Resimulation, TEXT("ResimulationErrorCorrectionSettings"), ErrorCorrectionStruct);

	bool bAllSet = SetBoolMember(GeneralStruct, General, TEXT("bOverrideSimProxyRepMode"), Setup.bOverrideSimProxyRepMode);
	bAllSet &= SetEnumMember(GeneralStruct, General, TEXT("SimProxyRepMode"), static_cast<int64>(Setup.SimProxyRepMode));
	bAllSet &= SetBoolMember(ResimulationStruct, Resimulation, TEXT("bOverrideResimulationErrorPositionThreshold"), Setup.bOverrideResimulationErrorPositionThreshold);
	bAllSet &= SetFloatMember(ResimulationStruct, Resimulation, TEXT("ResimulationErrorPositionThreshold"), Setup.ResimulationErrorPositionThreshold);
	bAllSet &= SetBoolMember(ErrorCorrectionStruct, ErrorCorrection, TEXT("bOverrideResimErrorInterpolationSettings"), Setup.bOverrideResimErrorInterpolationSettings);
	bAllSet &= SetFloatMember(ErrorCorrectionStruct, ErrorCorrection, TEXT("ResimErrorCorrectionDuration"), Setup.ResimErrorCorrectionDuration);
	if (!bAllSet)
	{
		UE_LOGF(LogNetPhysicsTests, Error, "A property of the network physics settings data asset the test body sets was not found by name");
	}

	UNetworkPhysicsSettingsComponent* SettingsComponent = NewObject<UNetworkPhysicsSettingsComponent>(this);
	SettingsComponent->SettingsDataAsset = Asset;
	SettingsComponent->RegisterComponent();
}

ANetPhysTestMeshBody::ANetPhysTestMeshBody()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);

	/** The mesh is set when the body begins play and knows its shape; until then the root has no physics state. */
	Mesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Mesh"));
	RootComponent = Mesh;
	Mesh->SetMobility(EComponentMobility::Movable);
	Mesh->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	Mesh->SetSimulatePhysics(true);
}

void ANetPhysTestMeshBody::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestMeshBody, Setup);
}

void ANetPhysTestMeshBody::BeginPlay()
{
	Super::BeginPlay();
	SetPhysicsReplicationMode(Setup.Mode);

	FRepMovement& Movement = GetReplicatedMovement_Mutable();
	Movement.LocationQuantizationLevel = Setup.LocationQuantization;
	Movement.VelocityQuantizationLevel = Setup.VelocityQuantization;
	Movement.RotationQuantizationLevel = Setup.RotationQuantization;

	/** The basic shapes are 100 cm across. */
	Mesh->SetWorldScale3D(Setup.HalfExtent / 50.0);
	Mesh->BodyInstance.SetMassOverride(Setup.MassKg, true);
	Mesh->BodyInstance.bUseCCD = Setup.bUseCCD;
	Mesh->BodyInstance.SleepFamily = Setup.bAllowSleep ? ESleepFamily::Normal : ESleepFamily::Custom;
	Mesh->BodyInstance.CustomSleepThresholdMultiplier = Setup.bAllowSleep ? 1.0f : 0.0f;
	/** Setting the mesh builds the physics state from the values above. */
	Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, Setup.MeshShape == ENetPhysTestMeshShape::Cone ? TEXT("/Engine/BasicShapes/Cone.Cone") : TEXT("/Engine/BasicShapes/Cylinder.Cylinder")));
	Mesh->SetEnableGravity(Setup.bEnableGravity);
	Mesh->SetLinearDamping(Setup.LinearDamping);
	Mesh->SetAngularDamping(Setup.AngularDamping);
	if (Setup.bHasMaterial)
	{
		Mesh->SetPhysMaterialOverride(Setup.MakeMaterial(this));
	}
	if (!Setup.bSimulatePhysics)
	{
		Mesh->SetSimulatePhysics(false);
	}
}

ANetPhysTestRagdollBody::ANetPhysTestRagdollBody()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);

	Mesh = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("Mesh"));
	RootComponent = Mesh;
	Mesh->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
}

void ANetPhysTestRagdollBody::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestRagdollBody, Setup);
}

void ANetPhysTestRagdollBody::BeginPlay()
{
	Super::BeginPlay();
	SetPhysicsReplicationMode(Setup.Mode);

	FRepMovement& Movement = GetReplicatedMovement_Mutable();
	Movement.LocationQuantizationLevel = Setup.LocationQuantization;
	Movement.VelocityQuantizationLevel = Setup.VelocityQuantization;
	Movement.RotationQuantizationLevel = Setup.RotationQuantization;

	Mesh->SetSkeletalMeshAsset(LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/Tutorial/SubEditors/TutorialAssets/Character/TutorialTPP.TutorialTPP")));
	Mesh->SetPhysicsAsset(LoadObject<UPhysicsAsset>(nullptr, TEXT("/Engine/Tutorial/SubEditors/TutorialAssets/Character/TutorialTPP_PhysicsAsset.TutorialTPP_PhysicsAsset")));
	Mesh->SetAllUseCCD(Setup.bUseCCD);
	Mesh->SetEnableGravity(Setup.bEnableGravity);
	Mesh->SetSimulatePhysics(Setup.bSimulatePhysics);
}

ANetPhysTestTerrain::ANetPhysTestTerrain()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComponent = Root;
	Root->SetMobility(EComponentMobility::Static);
}

void ANetPhysTestTerrain::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestTerrain, Kind);
}

void ANetPhysTestTerrain::BeginPlay()
{
	Super::BeginPlay();
	if (Kind == ENetPhysTestTerrainKind::HeightField)
	{
		UNetPhysTestHeightFieldComponent* HeightField = NewObject<UNetPhysTestHeightFieldComponent>(this);
		HeightField->SetMobility(EComponentMobility::Static);
		HeightField->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
		HeightField->SetupAttachment(Root);
		HeightField->RegisterComponent();
		Surface = HeightField;
	}
	else
	{
		BuildTriangleMesh();
	}
}

void UNetPhysTestHeightFieldComponent::OnCreatePhysicsState()
{
	/** Past the primitive's own body creation, which needs a body setup: the body is made here, the way a landscape's collision component makes its own. */
	USceneComponent::OnCreatePhysicsState();
	FPhysScene* PhysScene = GetWorld() ? GetWorld()->GetPhysicsScene() : nullptr;
	if (PhysScene == nullptr || BodyInstance.IsValidBodyInstance())
	{
		return;
	}
	const int32 NumCells = ANetPhysTestTerrain::NumCellsPerSide;
	const int32 NumSamplesPerSide = NumCells + 1;
	const double CellSize = ANetPhysTestTerrain::CellSize;
	const double HalfSize = 0.5 * NumCells * CellSize;
	TArray<Chaos::FReal> Heights;
	Heights.Reserve(NumSamplesPerSide * NumSamplesPerSide);
	for (int32 Row = 0; Row < NumSamplesPerSide; ++Row)
	{
		for (int32 Column = 0; Column < NumSamplesPerSide; ++Column)
		{
			Heights.Add(ANetPhysTestTerrain::GetSurfaceHeight(Column * CellSize - HalfSize, Row * CellSize - HalfSize));
		}
	}
	TArray<uint8> MaterialIndices;
	MaterialIndices.Init(0, NumCells * NumCells);
	Chaos::FHeightFieldPtr HeightField(new Chaos::FHeightField(MoveTemp(Heights), MoveTemp(MaterialIndices), NumSamplesPerSide, NumSamplesPerSide, Chaos::FVec3(CellSize, CellSize, 1.0)));

	FActorCreationParams Params;
	Params.InitialTM = GetComponentTransform();
	Params.InitialTM.SetScale3D(FVector(0));
	Params.bQueryOnly = false;
	Params.bStatic = true;
	Params.Scene = PhysScene;
	FPhysicsActorHandle Handle;
	FPhysicsInterface::CreateActor(Params, Handle);
	Chaos::FRigidBodyHandle_External& Body = Handle->GetGameThreadAPI();

	/** The samples start at the corner of the field; the terrain's lowest point is at its middle. */
	Chaos::FImplicitObjectPtr Geometry = MakeImplicitObjectPtr<Chaos::TImplicitObjectTransformed<Chaos::FReal, 3>>(Chaos::FImplicitObjectPtr(HeightField), Chaos::FRigidTransform3(Chaos::FVec3(-HalfSize, -HalfSize, 0.0), Chaos::FRotation3::Identity));
	TUniquePtr<Chaos::FPerShapeData> Shape = Chaos::FShapeInstanceProxy::Make(0, Geometry);
	FPhysicsFilterBuilder Builder(PhysScene);
	Builder.SetOwnerID(GetOwner()->GetUniqueID());
	Builder.SetComponentID(GetUniqueID());
	Builder.SetCollisionChannelIndex(GetCollisionObjectType());
	Builder.SetResponses(GetCollisionResponseToChannels());
	Builder.SetFlags(Chaos::EFilterFlags::SimpleCollision, true);
	Builder.SetFlags(Chaos::EFilterFlags::ComplexCollision, true);
	Builder.SetFlags(Chaos::EFilterFlags::CCD, true);
	Builder.SetFlags(Chaos::EFilterFlags::StaticShape, true);
	Shape->SetFilterInstanceData(Builder.BuildInstanceData());
	Shape->SetShapeFilterData(Builder.BuildShapeFilterData());
	TArray<Chaos::FMaterialHandle> Materials;
	Materials.Add(GEngine->DefaultPhysMaterial->GetPhysicsMaterial());
	Shape->SetMaterials(Materials);

	Body.SetGeometry(Geometry);
	Shape->UpdateShapeBounds(Chaos::FRigidTransform3(Body.X(), Body.R()));
	Chaos::FShapesArray Shapes;
	Shapes.Emplace(MoveTemp(Shape));
	Body.MergeShapesArray(MoveTemp(Shapes));

	BodyInstance.PhysicsUserData = FPhysicsUserData(&BodyInstance);
	BodyInstance.OwnerComponent = this;
	BodyInstance.SetPhysicsActor(Handle);
	Body.SetUserData(&BodyInstance.PhysicsUserData);

	FPhysicsCommand::ExecuteWrite(PhysScene, [PhysScene, Handle]()
	{
		TArray<FPhysicsActorHandle> Actors = { Handle };
		PhysScene->AddActorsToScene_AssumesLocked(Actors, /*bImmediate*/ true);
	});
	PhysScene->AddToComponentMaps(this, Handle);
}

void UNetPhysTestHeightFieldComponent::OnDestroyPhysicsState()
{
	if (FPhysScene* PhysScene = GetWorld() ? GetWorld()->GetPhysicsScene() : nullptr)
	{
		const FPhysicsActorHandle Handle = BodyInstance.GetPhysicsActor();
		if (FPhysicsInterface::IsValid(Handle))
		{
			PhysScene->RemoveFromComponentMaps(Handle);
		}
	}
	Super::OnDestroyPhysicsState();
}

double ANetPhysTestTerrain::GetSurfaceHeight(double OffsetX, double OffsetY)
{
	/** 50 cm up at 5 m from the lowest point: shallow enough for a box to stay where it lands, steep enough for a ball to roll. */
	return (OffsetX * OffsetX + OffsetY * OffsetY) / 5000.0;
}

void ANetPhysTestTerrain::BuildTriangleMesh()
{
	const int32 NumVerticesPerSide = NumCellsPerSide + 1;
	const double HalfSize = 0.5 * NumCellsPerSide * CellSize;
	UE::Geometry::FDynamicMesh3 Triangles;
	for (int32 Y = 0; Y < NumVerticesPerSide; ++Y)
	{
		for (int32 X = 0; X < NumVerticesPerSide; ++X)
		{
			const double OffsetX = X * CellSize - HalfSize;
			const double OffsetY = Y * CellSize - HalfSize;
			Triangles.AppendVertex(FVector3d(OffsetX, OffsetY, GetSurfaceHeight(OffsetX, OffsetY)));
		}
	}
	for (int32 Y = 0; Y < NumCellsPerSide; ++Y)
	{
		for (int32 X = 0; X < NumCellsPerSide; ++X)
		{
			const int32 Near = Y * NumVerticesPerSide + X;
			const int32 Far = Near + NumVerticesPerSide;
			/** Wound so both triangles of a cell face up. */
			Triangles.AppendTriangle(Near, Far, Near + 1);
			Triangles.AppendTriangle(Near + 1, Far, Far + 1);
		}
	}
	UDynamicMeshComponent* Mesh = NewObject<UDynamicMeshComponent>(this);
	Mesh->SetMobility(EComponentMobility::Static);
	Mesh->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
	Mesh->SetMesh(MoveTemp(Triangles));
	Mesh->SetupAttachment(Root);
	Mesh->RegisterComponent();
	Mesh->EnableComplexAsSimpleCollision();
	Surface = Mesh;
}

ANetPhysTestDistanceRelevantBody::ANetPhysTestDistanceRelevantBody()
{
	bAlwaysRelevant = false;
	SetNetCullDistanceSquared(RelevancyDistance * RelevancyDistance);
}

ANetPhysTestFloor::ANetPhysTestFloor()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;

	Box = CreateDefaultSubobject<UBoxComponent>(TEXT("Box"));
	RootComponent = Box;
	Box->InitBoxExtent(FVector(5000.0f, 5000.0f, HalfThickness));
	Box->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
	Box->SetMobility(EComponentMobility::Static);
}
