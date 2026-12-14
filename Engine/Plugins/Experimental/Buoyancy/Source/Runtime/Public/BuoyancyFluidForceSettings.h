// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/EnumAsByte.h"
#include "Engine/EngineTypes.h"
#include "Math/Vector.h"
#include "UObject/Interface.h"
#include "UObject/ObjectMacros.h"
#include "BuoyancyFluidForceSettings.generated.h"

class USceneComponent;

/**
 * How one fluid's forces reach Chaos bodies. The fluid's controller (a Flip Fluid actor) owns these through
 * IBuoyancyFluidForceSettingsProvider; a Fluid Body Forces data interface without a provider uses its own copy. The
 * data interface reads them every tick and every result carries them to the physics thread, so an edit applies from
 * the next readback without restarting the fluid.
 */
USTRUCT(BlueprintType)
struct FBuoyancyFluidForceSettings
{
	GENERATED_BODY()

	/** Object type a simulating body must have to receive fluid forces. With a trace channel the fluid finds no bodies. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Bodies")
	TEnumAsByte<ECollisionChannel> ObjectChannel = ECC_PhysicsBody;

	/** When false the forces are still computed, read back and logged, and nothing is applied to the bodies (debugging). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Forces")
	bool bApplyForces = true;

	/**
	 * Largest velocity change the fluid's solve may apply to a body in a physics step of 1/30 s, 0 for no limit. Scaled
	 * with the step, so the limit is the same acceleration (6 g at 200) at any frame rate. Turns a pressure spike into a
	 * bump. Fins and skin friction are not under it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Forces", meta = (ClampMin = "0.0", Units = "cm/s"))
	float MaxDeltaVelocity = 200.f;

	/** Largest angular velocity change the fluid's solve may apply to a body in a physics step of 1/30 s, rad/s, 0 for no limit; scaled with the step like Max Delta Velocity. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Forces", meta = (ClampMin = "0.0"))
	float MaxDeltaAngularVelocity = 2.f;

	/**
	 * A result is held and applied every physics step until the next one replaces it, for at most this many of the
	 * fluid steps it covered. Readbacks arrive every fluid step while a body is in the fluid's box, so going this long
	 * without one means the body left the box or the fluid stopped.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "Coupling|Forces", meta = (ClampMin = "1.0"))
	float ResultMaxAgeDurations = 4.f;

	/** Fixed point counts per dyne s for the GPU impulse sums. Larger is more precise but overflows sooner (int32 per slot). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "Coupling|Forces", meta = (ClampMin = "0.000001"))
	float ForcePrecision = 0.1f;

	/** Fixed point counts per dyne cm s for the GPU angular impulse sums. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "Coupling|Forces", meta = (ClampMin = "0.000001"))
	float TorquePrecision = 0.01f;

	/**
	 * Skin friction over the wetted surface: the ITTC-57 flat-plate coefficient on the body's length and the far-field
	 * relative velocity, applied to each wetted facet's tangential flow. The pressure force already carries the form drag
	 * of everything the grid resolves; this is the part the grid cannot see.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Drag")
	bool bEnableSkinFriction = true;

	/** Form factor (1 + k) on the flat-plate friction; 1.1 to 1.3 for hull shapes. The one scale on the skin friction: raise or lower it to taste. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Drag", meta = (ClampMin = "0.0", EditCondition = "bEnableSkinFriction"))
	float SkinFrictionFormFactor = 1.2f;

	/** Kinematic viscosity of the water for the Reynolds number, cm^2/s; 0.01 for water at 20 C. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "Coupling|Drag", meta = (ClampMin = "0.000001", EditCondition = "bEnableSkinFriction"))
	float KinematicViscosity = 0.01f;

	/**
	 * Stabilization, not physics, off by default: pulls the body's velocity toward the far-field fluid velocity (the wetted
	 * cells' when the band below holds no fluid) every physics step, scaled by the submerged fraction. 1/s. The pressure
	 * force and the skin friction carry the real drag; the damping that steadies a body is Heave and Tilt Damping Ratio.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Drag", meta = (ClampMin = "0.0"))
	float LinearDamping = 0.f;

	/** Stabilization of rotation toward rest in the world every physics step, scaled by the submerged fraction, off by default. 1/s. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Drag", meta = (ClampMin = "0.0"))
	float AngularDamping = 0.f;

	/**
	 * Heave damping as a fraction of critical for the body's measured waterplane stiffness and the mass the fluid moves,
	 * applied inside the pressure solve. It acts on the body's vertical velocity against the rate the water surface around
	 * it rises with, so the body's own bob is damped and its rise with a wave is not. 0 disables; 0.3 takes the chop out
	 * of a light body without deadening it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Drag", meta = (ClampMin = "0.0", ClampMax = "2.0"))
	float HeaveDampingRatio = 0.3f;

	/** The same for roll and pitch, from the measured tilt stiffness and the body's inertia about the horizontal axes, inside the solve. 0 disables. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Drag", meta = (ClampMin = "0.0", ClampMax = "2.0"))
	float TiltDampingRatio = 0.3f;

	/**
	 * Scales the lift and drag of every Buoyancy Fin component on the coupled bodies; 0 turns the fins off. The fins are
	 * sub-grid: their force comes from the body's velocity at the fin against the fluid's far-field velocity, not from
	 * the grid, which cannot resolve them.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Fins", meta = (ClampMin = "0.0"))
	float FinLiftScale = 1.f;

	/**
	 * Inner edge of the band the far-field velocity is averaged over, in cells outside the body's bounding box. The cut
	 * cells within one cell of the body move with it, so stay past them.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Drag", meta = (ClampMin = "1.0"))
	float FarFieldBandMinCells = 2.f;

	/** Outer edge of that band, in cells, taken as at least one cell past the inner edge. Wider averages more cells and reaches farther from the body. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coupling|Drag", meta = (ClampMin = "1.0"))
	float FarFieldBandMaxCells = 4.f;

	/** Log one line a second per body: height, force over weight and the implicit solve's convergence. "Log LogBuoyancyFluidForces Verbose" adds the line per physics step the summary is built from. Not saved: a level cannot be left logging. */
	UPROPERTY(EditAnywhere, Transient, BlueprintReadWrite, Category = "Debug")
	bool bLogForces = false;

	/** Log one line a second: how many readbacks arrived, their lag in render frames and the fluid time each covered. "Log LogNiagaraFluidBodyForces Verbose" adds a line per readback and the stiffness sums. Not saved. */
	UPROPERTY(EditAnywhere, Transient, BlueprintReadWrite, Category = "Debug")
	bool bLogReadbacks = false;

	/** Draw the fluid force (cyan) and torque (magenta) applied to each body. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Debug")
	bool bDebugDraw = false;

	/** Debug arrow length in cm per kg cm/s^2 of force; torque arrows use the same scale per kg cm^2/s^2 over 100. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Debug", meta = (ClampMin = "0.0", EditCondition = "bDebugDraw"))
	float DebugDrawScale = 0.001f;
};

/**
 * Implemented by the component that owns a fluid's force settings, on the actor that owns the fluid's Niagara component.
 * Native only: the data interface calls it through the C++ vtable every tick.
 */
UINTERFACE(MinimalAPI, NotBlueprintable)
class UBuoyancyFluidForceSettingsProvider : public UInterface
{
	GENERATED_BODY()
};

class IBuoyancyFluidForceSettingsProvider
{
	GENERATED_BODY()

public:
	virtual const FBuoyancyFluidForceSettings& GetFluidForceSettings() const = 0;

	/** Whether these settings belong to the fluid running in FluidComponent. An actor with several fluids has one provider each. */
	virtual bool ProvidesFluidForceSettingsFor(const USceneComponent* FluidComponent) const
	{
		return true;
	}
};
