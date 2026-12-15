// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "BuoyancyFluidForceSettings.h"
#include "Components/SceneComponent.h"
#include "Containers/ArrayView.h"
#include "GameFramework/Actor.h"
#include "Math/Vector.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "FlipFluidActor.generated.h"

#define UE_API WATERADVANCED_API

class UBoxComponent;
class UNiagaraComponent;
class UStaticMeshComponent;
class UNiagaraSystem;

/**
 * One place for the settings of a FLIP fluid coupled to Chaos bodies: the Niagara system's user parameters (domain,
 * resolution, water height, solver), how its forces reach the bodies, and the debug toggles. Pushes the parameters to
 * the Niagara component it drives whenever they change, in the editor and during play, and reinitializes the system
 * when the domain or resolution change. The Fluid Body Forces data interface reads the force settings from here through
 * IBuoyancyFluidForceSettingsProvider. The data interface parameters (collision meshes, fluid body forces) stay on the
 * Niagara component.
 *
 * Keep the component at scale 1: World Grid Extents, the cell size and the pool border are world sizes with no scale in
 * them, while a scale resizes the pool colliders attached here.
 */
UCLASS(MinimalAPI, BlueprintType, ClassGroup = Water, HideCategories = (Physics, Collision, Navigation, LOD, Cooking), meta = (BlueprintSpawnableComponent))
class UFlipFluidComponent : public USceneComponent, public IBuoyancyFluidForceSettingsProvider
{
	GENERATED_BODY()

public:
	/**
	 * The FLIP system to run: one that exposes the user parameters this component sets. Unset leaves the Niagara
	 * component's own asset alone. Parameters the system doesn't expose are skipped with a warning.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Simulation")
	TObjectPtr<UNiagaraSystem> FluidSystem;

	/**
	 * Size of the simulation box in cm. It is centered on this component in X and Y, starts at it in Z, and follows its
	 * rotation. Read-only on an actor that sizes the box from its own settings (a surf pool: Pool Length, Pool Width and
	 * Domain Height).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Domain", meta = (ClampMin = "1.0"))
	FVector WorldGridExtents = FVector(600.0, 600.0, 75.0);

	/** Grid cells along the box's longest side; the cell size follows from the extents (see GetCellSize). The outer two cells of every closed face are solid, so the box must be more than two cells tall and four across to hold water. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Domain", meta = (ClampMin = "8", ClampMax = "512"))
	int32 NumCellsMaxAxis = 160;

	/** Cell size the extents and cell count give, cm, shown so boards and rails can be sized in cells. Derived, not saved. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Transient, Category = "Domain", meta = (Units = "cm"))
	float CellSize = 0.f;

	/** Height of the water the tank starts with, above the bottom of the box. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Domain", meta = (ClampMin = "0.0", Units = "cm"))
	float WaterHeight = 50.f;

	/** FLIP particles seeded per cell; more resolves thin sheets better and costs memory and time. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Solver", meta = (ClampMin = "1", ClampMax = "64"))
	int32 ParticlesPerCell = 4;

	/** Pressure solver iterations per step; too few leave the water compressible and leaky. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Solver", meta = (ClampMin = "1"))
	int32 PressureIterations = 150;

	/**
	 * How many times per step the rigid bodies' velocities are re-solved inside the pressure solve. The pressure
	 * iterations are split evenly over the passes (see Pressure Iterations Per Body Pass); more passes converge
	 * heavier bodies, fewer give each pass more of the water's iterations. At least two: the first pass only solves
	 * the water, the force on the bodies is summed from the pressure a pass has produced.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Solver", meta = (ClampMin = "2", ClampMax = "64"))
	int32 BodyPasses = 15;

	/** Pressure Iterations / Body Passes, rounded up to an even count (a red-black sweep is two iterations). */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Transient, Category = "Solver")
	int32 PressureIterationsPerBodyPass = 10;

	/** Scales the velocity colliders impart to the fluid. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Solver", meta = (ClampMin = "0.0"))
	float CollisionVelocityMultiplier = 1.f;

	/**
	 * Chaos walls along the four sides of the box, their inner faces on the fluid's own walls (the solid border cells),
	 * so bodies stop where the water does. They follow the extents and resolution.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Pool")
	bool bPoolWalls = true;

	/** A Chaos floor on the fluid's floor (the bottom border cells). Off where the level's own floor is the pool floor. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Pool")
	bool bPoolFloor = true;

	/** Draw the pool walls (the engine cube in its default material). Off keeps them as invisible colliders. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Pool")
	bool bPoolWallsVisible = true;

	/** Draw the pool floor. Off by default so the level under the water stays visible. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Pool")
	bool bPoolFloorVisible = false;

	// Displayed through its own categories (Coupling|Forces and so on), not this one
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling", meta = (ShowOnlyInnerProperties))
	FBuoyancyFluidForceSettings Coupling;

	/** The system's own bounds drawing. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Debug")
	bool bShowBounds = true;

	/**
	 * The Niagara component this drives, which must sit on the same actor: the data interface finds these settings
	 * through that component's owner. AFlipFluid sets its own; a Blueprint adding this component to another actor sets
	 * one here. When this component is already registered the settings are pushed to it at once, with a restart;
	 * otherwise they are pushed when it registers, with a restart if the Niagara component is running by then. A push
	 * reaches only a Niagara component that has its system: set the system through Fluid System, or call
	 * PushSettings(true) after giving the Niagara component an asset from code.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flip Fluid")
	UE_API void SetNiagaraComponent(UNiagaraComponent* InNiagaraComponent);

	/**
	 * For an owner that sets World Grid Extents from its own settings: the property is then shown read-only, so an edit
	 * that the owner would overwrite cannot be typed in.
	 */
	void SetWorldGridExtentsOwnedByActor(bool bInOwnedByActor)
	{
		bWorldGridExtentsOwnedByActor = bInOwnedByActor;
	}

	UFUNCTION(BlueprintPure, Category = "Flip Fluid")
	UNiagaraComponent* GetNiagaraComponent() const
	{
		return NiagaraComponent;
	}

	/**
	 * Writes every setting to the Niagara component. Runs on registration and after edits; call it after changing
	 * properties from code. bReinitialize restarts the fluid, which the domain, resolution and water height need.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flip Fluid")
	UE_API void PushSettings(bool bReinitialize);

	/** Cell size the extents and cell count give, cm. The grids' global resolution multiplier (fx.Niagara.Grid3D.ResolutionMultiplier) is not in it: the border and the pool colliders are placed for a multiplier of 1. */
	UFUNCTION(BlueprintPure, Category = "Flip Fluid")
	UE_API float GetCellSize() const;

	/** Thickness of the solid border the fluid keeps on its closed faces, cm: the floor's top and the walls' inner faces sit here. */
	UFUNCTION(BlueprintPure, Category = "Flip Fluid")
	UE_API float GetPoolBorder() const;

	/**
	 * The Chaos colliders around the domain, owned by the actor and attached to this component: the walls in +X, -X, +Y,
	 * -Y order and the floor. Sized and enabled from here whenever the domain or the Pool settings change. They are
	 * placed in this component's frame, and the fluid's domain is the Niagara component's: the two agree while the
	 * Niagara component sits at this component's transform, as AFlipFluid's does.
	 */
	UE_API void SetPoolColliders(TArrayView<const TObjectPtr<UStaticMeshComponent>> InWalls, UStaticMeshComponent* InFloor);

#if WITH_EDITORONLY_DATA
	/** Editor box drawn around the simulation domain; owned by the actor. */
	void SetDomainBox(UBoxComponent* InDomainBox)
	{
		DomainBox = InDomainBox;
	}
#endif

	//~ Begin IBuoyancyFluidForceSettingsProvider Interface
	virtual const FBuoyancyFluidForceSettings& GetFluidForceSettings() const override
	{
		return Coupling;
	}
	UE_API virtual bool ProvidesFluidForceSettingsFor(const USceneComponent* FluidComponent) const override;
	//~ End IBuoyancyFluidForceSettingsProvider Interface

	//~ Begin UActorComponent Interface
	UE_API virtual void OnRegister() override;
	//~ End UActorComponent Interface

#if WITH_EDITOR
	//~ Begin UObject Interface
	UE_API virtual bool CanEditChange(const FProperty* InProperty) const override;
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	UE_API virtual void PostEditUndo() override;
	//~ End UObject Interface
#endif

private:
	// Cell size, the pool colliders and the editor domain box follow the extents and cell count
	void UpdateDerivedValues();
	void UpdatePoolColliders();

	UPROPERTY()
	TObjectPtr<UNiagaraComponent> NiagaraComponent;

	// Set by an owner that writes World Grid Extents itself; not saved, the owner sets it when it is constructed
	bool bWorldGridExtentsOwnedByActor = false;

	// A Niagara component handed over before registration may already run on its own domain, resolution and water
	bool bRestartOnRegister = false;

	// The warning for a box with no room for water is issued once, until the box has room again
	bool bWarnedNoRoom = false;

	UPROPERTY()
	TObjectPtr<UStaticMeshComponent> PoolWalls[4];

	UPROPERTY()
	TObjectPtr<UStaticMeshComponent> PoolFloor;

	// The system the missing-parameter warning was last issued for, so it fires once per system rather than per edit
	TWeakObjectPtr<const UNiagaraSystem> WarnedSystem;

#if WITH_EDITORONLY_DATA
	UPROPERTY()
	TObjectPtr<UBoxComponent> DomainBox;
#endif
};

/**
 * A coupled FLIP fluid: a UFlipFluidComponent root holding every setting, the Niagara component it drives, the Chaos
 * colliders that make the domain a pool for the bodies, and an editor box showing the domain.
 */
UCLASS(MinimalAPI, BlueprintType, HideCategories = (Physics, Replication, Input, Collision))
class AFlipFluid : public AActor
{
	GENERATED_BODY()

public:
	UE_API AFlipFluid(const FObjectInitializer& ObjectInitializer);

	UFUNCTION(BlueprintPure, Category = "Flip Fluid")
	UFlipFluidComponent* GetFlipFluidComponent() const
	{
		return FlipFluidComponent;
	}

	UFUNCTION(BlueprintPure, Category = "Flip Fluid")
	UNiagaraComponent* GetNiagaraComponent() const
	{
		return NiagaraComponent;
	}

private:
	UPROPERTY(VisibleAnywhere, Category = "Flip Fluid")
	TObjectPtr<UFlipFluidComponent> FlipFluidComponent;

	/**
	 * Holds the system's data interface parameters; its scalar user parameters are overwritten by the Flip Fluid component on
	 * every push, so they are kept out of the way under Advanced.
	 */
	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Flip Fluid")
	TObjectPtr<UNiagaraComponent> NiagaraComponent;

	/** Chaos walls in +X, -X, +Y, -Y order and the floor; the Flip Fluid component places them on the fluid's own walls and floor. */
	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Flip Fluid")
	TObjectPtr<UStaticMeshComponent> PoolWalls[4];

	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Flip Fluid")
	TObjectPtr<UStaticMeshComponent> PoolFloor;

#if WITH_EDITORONLY_DATA
	UPROPERTY()
	TObjectPtr<UBoxComponent> DomainBox;
#endif
};

#undef UE_API
