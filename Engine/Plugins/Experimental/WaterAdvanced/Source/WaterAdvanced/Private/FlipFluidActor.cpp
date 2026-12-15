// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FlipFluidActor.h"
#include "Components/BoxComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Containers/UnrealString.h"
#include "Engine/CollisionProfile.h"
#include "Engine/EngineTypes.h"
#include "Engine/StaticMesh.h"
#include "Logging/LogMacros.h"
#include "Math/Color.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "NiagaraTypes.h"
#include "NiagaraUserRedirectionParameterStore.h"
#include "UObject/ConstructorHelpers.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(FlipFluidActor)

DEFINE_LOG_CATEGORY_STATIC(LogFlipFluid, Log, All);

namespace FlipFluidLocal
{
	// User parameters of a coupled FLIP system
	static const FName NAME_WorldGridExtents("User.World Grid Extents");
	static const FName NAME_NumCellsMaxAxis("User.Num Cells Max Axis");
	static const FName NAME_WaterHeight("User.Water Height");
	static const FName NAME_ParticlesPerCell("User.Particles Per Cell");
	static const FName NAME_PressureIterations("User.Pressure Iterations");
	static const FName NAME_BodyPasses("User.Body Passes");
	static const FName NAME_CollisionVelocityMult("User.Collision Velocity Mult");
	static const FName NAME_ShowBounds("User.Show Bounds");

	// Compute Boundary makes the outer two cells of every closed face solid (its Border Width), so the water's walls and
	// floor sit that far inside the box; the top face is open
	constexpr int32 PoolBorderCells = 2;

	// A box too small for its solid border holds no water, and its floor would lie above it
	static bool HasRoomForWater(const FVector& Extents, double Border)
	{
		return Border < Extents.Z && 2.0 * Border < FMath::Min(Extents.X, Extents.Y);
	}
	// Thick enough that a fast body cannot tunnel through in a step
	constexpr double PoolWallThickness = 100.0;
	// The pool pieces are the engine cube, 100 cm a side, scaled
	constexpr double PoolCubeSize = 100.0;

	// SetVariable* adds a parameter the system doesn't expose as a dead override and the system keeps its default, so
	// check first and collect the misses
	bool HasUserParameter(const FNiagaraUserRedirectionParameterStore& ExposedParameters, const FNiagaraTypeDefinition& Type, const FName& Name, TArray<FName, TInlineAllocator<8>>& OutMissing)
	{
		if (ExposedParameters.IndexOf(FNiagaraVariableBase(Type, Name)) == INDEX_NONE)
		{
			OutMissing.Add(Name);
			return false;
		}
		return true;
	}
}

void UFlipFluidComponent::SetNiagaraComponent(UNiagaraComponent* InNiagaraComponent)
{
	if (NiagaraComponent != InNiagaraComponent)
	{
		NiagaraComponent = InNiagaraComponent;
		if (IsRegistered())
		{
			// with a restart: the domain, the resolution and the water are read when the system starts
			PushSettings(true);
		}
		else
		{
			bRestartOnRegister = true;
		}
	}
}

bool UFlipFluidComponent::ProvidesFluidForceSettingsFor(const USceneComponent* FluidComponent) const
{
	return FluidComponent == NiagaraComponent;
}

void UFlipFluidComponent::SetPoolColliders(TArrayView<const TObjectPtr<UStaticMeshComponent>> InWalls, UStaticMeshComponent* InFloor)
{
	const int32 NumWalls = static_cast<int32>(UE_ARRAY_COUNT(PoolWalls));
	for (int32 WallIndex = 0; WallIndex < NumWalls; ++WallIndex)
	{
		PoolWalls[WallIndex] = InWalls.IsValidIndex(WallIndex) ? InWalls[WallIndex] : nullptr;
	}
	PoolFloor = InFloor;

	// Registration sizes them with the rest of the derived values; colliders handed over after it missed that
	if (IsRegistered())
	{
		UpdatePoolColliders();
	}
}

float UFlipFluidComponent::GetCellSize() const
{
	return NumCellsMaxAxis > 0 ? float(WorldGridExtents.GetAbsMax() / NumCellsMaxAxis) : 0.f;
}

float UFlipFluidComponent::GetPoolBorder() const
{
	return FlipFluidLocal::PoolBorderCells * GetCellSize();
}

void UFlipFluidComponent::PushSettings(bool bReinitialize)
{
	using namespace FlipFluidLocal;

	UpdateDerivedValues();

	const bool bNoRoom = !HasRoomForWater(WorldGridExtents, GetPoolBorder());
	if (bNoRoom && !bWarnedNoRoom)
	{
		UE_LOGF(LogFlipFluid, Warning, "%ls: the fluid's solid border (%d cells of %.1f cm) leaves no room for water in a box of %ls, and the pool's walls and floor stay off; raise Num Cells Max Axis or World Grid Extents", *GetPathName(), PoolBorderCells, GetCellSize(), *WorldGridExtents.ToString());
	}
	bWarnedNoRoom = bNoRoom;

	if (NiagaraComponent == nullptr)
	{
		return;
	}

	// Keep the override parameters through the asset change: the data interface settings live there. An unset Fluid
	// System leaves whatever the component runs alone. SetAsset starts the new system before the values below reach it,
	// so it gets the restart as well.
	if (FluidSystem != nullptr && NiagaraComponent->GetAsset() != FluidSystem)
	{
		NiagaraComponent->SetAsset(FluidSystem, false);
		bReinitialize = true;
	}

	const UNiagaraSystem* System = NiagaraComponent->GetAsset();
	if (System == nullptr)
	{
		return;
	}

	const FNiagaraUserRedirectionParameterStore& Exposed = System->GetExposedParameters();
	TArray<FName, TInlineAllocator<8>> MissingParameters;
	if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetVec3Def(), NAME_WorldGridExtents, MissingParameters))
	{
		NiagaraComponent->SetVariableVec3(NAME_WorldGridExtents, WorldGridExtents);
	}
	if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetIntDef(), NAME_NumCellsMaxAxis, MissingParameters))
	{
		NiagaraComponent->SetVariableInt(NAME_NumCellsMaxAxis, NumCellsMaxAxis);
	}
	if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetFloatDef(), NAME_WaterHeight, MissingParameters))
	{
		NiagaraComponent->SetVariableFloat(NAME_WaterHeight, WaterHeight);
	}
	if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetIntDef(), NAME_ParticlesPerCell, MissingParameters))
	{
		NiagaraComponent->SetVariableInt(NAME_ParticlesPerCell, ParticlesPerCell);
	}
	if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetIntDef(), NAME_PressureIterations, MissingParameters))
	{
		NiagaraComponent->SetVariableInt(NAME_PressureIterations, PressureIterations);
	}
	if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetIntDef(), NAME_BodyPasses, MissingParameters))
	{
		NiagaraComponent->SetVariableInt(NAME_BodyPasses, FMath::Max(BodyPasses, 2));
	}
	if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetFloatDef(), NAME_CollisionVelocityMult, MissingParameters))
	{
		NiagaraComponent->SetVariableFloat(NAME_CollisionVelocityMult, CollisionVelocityMultiplier);
	}
	if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetBoolDef(), NAME_ShowBounds, MissingParameters))
	{
		NiagaraComponent->SetVariableBool(NAME_ShowBounds, bShowBounds);
	}

	if (!MissingParameters.IsEmpty() && WarnedSystem != System)
	{
		WarnedSystem = System;
		const FString Missing = FString::JoinBy(MissingParameters, TEXT(", "), [](const FName& Name) { return Name.ToString(); });
		UE_LOGF(LogFlipFluid, Warning, "%ls: %ls does not expose %ls, so those settings have no effect", *GetPathName(), *System->GetPathName(), *Missing);
	}

	if (bReinitialize && NiagaraComponent->IsActive())
	{
		NiagaraComponent->ReinitializeSystem();
	}
}

void UFlipFluidComponent::UpdateDerivedValues()
{
	CellSize = GetCellSize();
	// the same split the emitter makes: even, and never fewer iterations in total than the setting
	const int32 Passes = FMath::Max(BodyPasses, 2);
	PressureIterationsPerBodyPass = 2 * ((PressureIterations + 2 * Passes - 1) / (2 * Passes));

	UpdatePoolColliders();

#if WITH_EDITORONLY_DATA
	if (DomainBox != nullptr)
	{
		// Grid3D_CreateUnitToWorldTransform puts the owner at the bottom center of the box
		DomainBox->SetRelativeLocation(FVector(0.0, 0.0, 0.5 * WorldGridExtents.Z));
		DomainBox->SetBoxExtent(0.5 * WorldGridExtents, false);
	}
#endif
}

void UFlipFluidComponent::UpdatePoolColliders()
{
	using namespace FlipFluidLocal;

	// Inner faces on the solid border; the walls reach one thickness above the open top so a body thrown out of the
	// water still meets them, and overlap at the corners
	const double Border = GetPoolBorder();
	const bool bRoom = HasRoomForWater(WorldGridExtents, Border);
	const double HalfX = FMath::Max(0.5 * WorldGridExtents.X - Border, 0.0);
	const double HalfY = FMath::Max(0.5 * WorldGridExtents.Y - Border, 0.0);
	const double FloorZ = Border;
	const double TopZ = WorldGridExtents.Z + PoolWallThickness;
	const double HalfThickness = 0.5 * PoolWallThickness;
	const double WallCenterZ = 0.5 * (FloorZ + TopZ);
	const double WallHalfHeight = 0.5 * (TopZ - FloorZ);
	const FVector WallCenters[4] =
	{
		FVector(HalfX + HalfThickness, 0.0, WallCenterZ),
		FVector(-HalfX - HalfThickness, 0.0, WallCenterZ),
		FVector(0.0, HalfY + HalfThickness, WallCenterZ),
		FVector(0.0, -HalfY - HalfThickness, WallCenterZ)
	};
	const FVector WallExtents[4] =
	{
		FVector(HalfThickness, HalfY + PoolWallThickness, WallHalfHeight),
		FVector(HalfThickness, HalfY + PoolWallThickness, WallHalfHeight),
		FVector(HalfX + PoolWallThickness, HalfThickness, WallHalfHeight),
		FVector(HalfX + PoolWallThickness, HalfThickness, WallHalfHeight)
	};
	const int32 NumWalls = static_cast<int32>(UE_ARRAY_COUNT(PoolWalls));
	for (int32 WallIndex = 0; WallIndex < NumWalls; ++WallIndex)
	{
		if (UStaticMeshComponent* Wall = PoolWalls[WallIndex])
		{
			Wall->SetRelativeLocation(WallCenters[WallIndex]);
			Wall->SetRelativeScale3D(2.0 * WallExtents[WallIndex] / PoolCubeSize);
			Wall->SetCollisionEnabled(bPoolWalls && bRoom ? ECollisionEnabled::PhysicsOnly : ECollisionEnabled::NoCollision);
			Wall->SetVisibility(bPoolWalls && bRoom && bPoolWallsVisible);
		}
	}
	if (PoolFloor != nullptr)
	{
		PoolFloor->SetRelativeLocation(FVector(0.0, 0.0, FloorZ - HalfThickness));
		PoolFloor->SetRelativeScale3D(2.0 * FVector(HalfX + PoolWallThickness, HalfY + PoolWallThickness, HalfThickness) / PoolCubeSize);
		PoolFloor->SetCollisionEnabled(bPoolFloor && bRoom ? ECollisionEnabled::PhysicsOnly : ECollisionEnabled::NoCollision);
		PoolFloor->SetVisibility(bPoolFloor && bRoom && bPoolFloorVisible);
	}
}

void UFlipFluidComponent::OnRegister()
{
	Super::OnRegister();

	// A registration alone keeps a running fluid as it is. The restart is for a Niagara component handed over since the
	// last one, and does nothing when that component is not active yet, which is the order on an actor that owns both.
	PushSettings(bRestartOnRegister);
	bRestartOnRegister = false;
}

#if WITH_EDITOR
bool UFlipFluidComponent::CanEditChange(const FProperty* InProperty) const
{
	if (bWorldGridExtentsOwnedByActor && InProperty != nullptr && InProperty->GetFName() == GET_MEMBER_NAME_CHECKED(UFlipFluidComponent, WorldGridExtents))
	{
		return false;
	}
	return Super::CanEditChange(InProperty);
}

void UFlipFluidComponent::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// The grid is built from the domain and resolution when the system starts, and the water from the water height;
	// the rest is read every tick. Sliders fire interactive changes per pixel, so restart only once they settle.
	const FName MemberName = PropertyChangedEvent.MemberProperty != nullptr ? PropertyChangedEvent.MemberProperty->GetFName() : NAME_None;
	const bool bNeedsRestart =
		MemberName == GET_MEMBER_NAME_CHECKED(UFlipFluidComponent, FluidSystem) ||
		MemberName == GET_MEMBER_NAME_CHECKED(UFlipFluidComponent, WorldGridExtents) ||
		MemberName == GET_MEMBER_NAME_CHECKED(UFlipFluidComponent, NumCellsMaxAxis) ||
		MemberName == GET_MEMBER_NAME_CHECKED(UFlipFluidComponent, WaterHeight) ||
		MemberName == GET_MEMBER_NAME_CHECKED(UFlipFluidComponent, ParticlesPerCell);
	if (bNeedsRestart && PropertyChangedEvent.ChangeType == EPropertyChangeType::Interactive)
	{
		// New extents on the old grid stretch the running fluid; show the box moving and push once the drag ends
		UpdateDerivedValues();
		return;
	}
	PushSettings(bNeedsRestart);
}

void UFlipFluidComponent::PostEditUndo()
{
	Super::PostEditUndo();

	// Undo reaches PostEditChangeProperty without a property, which would push without the restart the domain needs
	PushSettings(true);
}
#endif

AFlipFluid::AFlipFluid(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	FlipFluidComponent = CreateDefaultSubobject<UFlipFluidComponent>(TEXT("FlipFluidComponent"));
	RootComponent = FlipFluidComponent;

	NiagaraComponent = CreateDefaultSubobject<UNiagaraComponent>(TEXT("NiagaraComponent"));
	NiagaraComponent->SetupAttachment(FlipFluidComponent);
	FlipFluidComponent->SetNiagaraComponent(NiagaraComponent);

	// Plain blocking cubes: the fluid never sees them (its own border is the wall it simulates against), only the bodies do.
	// Physics only (UpdatePoolColliders): they hold simulating bodies in, and no trace, camera or pawn query stops at them.
	static ConstructorHelpers::FObjectFinder<UStaticMesh> CubeFinder(TEXT("/Engine/BasicShapes/Cube.Cube"));
	auto CreatePoolCollider = [this](const TCHAR* Name) -> UStaticMeshComponent*
	{
		UStaticMeshComponent* Collider = CreateDefaultSubobject<UStaticMeshComponent>(Name);
		Collider->SetupAttachment(FlipFluidComponent);
		if (CubeFinder.Succeeded())
		{
			Collider->SetStaticMesh(CubeFinder.Object);
		}
		Collider->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
		Collider->SetGenerateOverlapEvents(false);
		Collider->SetCanEverAffectNavigation(false);
		return Collider;
	};
	PoolWalls[0] = CreatePoolCollider(TEXT("PoolWallPosX"));
	PoolWalls[1] = CreatePoolCollider(TEXT("PoolWallNegX"));
	PoolWalls[2] = CreatePoolCollider(TEXT("PoolWallPosY"));
	PoolWalls[3] = CreatePoolCollider(TEXT("PoolWallNegY"));
	PoolFloor = CreatePoolCollider(TEXT("PoolFloor"));
	FlipFluidComponent->SetPoolColliders(MakeArrayView(PoolWalls), PoolFloor);

#if WITH_EDITORONLY_DATA
	DomainBox = CreateEditorOnlyDefaultSubobject<UBoxComponent>(TEXT("DomainBox"));
	if (DomainBox != nullptr)
	{
		DomainBox->SetupAttachment(FlipFluidComponent);
		DomainBox->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		DomainBox->SetGenerateOverlapEvents(false);
		DomainBox->SetCanEverAffectNavigation(false);
		DomainBox->bHiddenInGame = true;
		DomainBox->ShapeColor = FColor(64, 160, 255);
		DomainBox->SetIsVisualizationComponent(true);
		FlipFluidComponent->SetDomainBox(DomainBox);
	}
#endif
}
