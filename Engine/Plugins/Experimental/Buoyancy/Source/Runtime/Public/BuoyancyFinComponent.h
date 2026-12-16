// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Quat.h"
#include "Math/Vector.h"
#include "ProceduralMeshComponent.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "BuoyancyFinComponent.generated.h"

class FArchive;
class UMaterialInterface;

/** Which face of a fin is flat. */
UENUM(BlueprintType)
enum class EBuoyancyFinFoil : uint8
{
	/** Both faces curved: no lift at zero angle. Center fins. */
	Symmetric,
	/** Flat face toward the board's centerline, curved face outboard: lifts outboard at zero angle, as thruster side fins do. */
	FlatFaceInboard
};

/**
 * A surfboard fin on a body the fluid couples, described the way fin makers describe one: base, depth, rake, cant, toe
 * and foil. The coupling adds its lift and drag to the body every physics step from the body's velocity at the fin and
 * the fluid's far-field velocity; the grid never sees the fin, which it could not resolve. The component builds its
 * own mesh from the same numbers, so what you see is what pushes.
 *
 * Attach it to the simulating mesh with its location at the middle of the base on the hull bottom and its X along the
 * board's forward axis; toe and cant are settings on top of that, so the component itself normally stays unrotated.
 * Several fins are several components. The fluid's Coupling|Fins settings scale every fin at once. The fin's size is
 * its settings': a scale on the component or the board moves the fin and does not change its area or its force.
 */
UCLASS(MinimalAPI, ClassGroup = Physics, meta = (BlueprintSpawnableComponent, DisplayName = "Buoyancy Fin"), HideCategories = (Physics, Collision, Navigation, LOD, Cooking, Tags, Activation, ProceduralMesh))
class UBuoyancyFinComponent : public UProceduralMeshComponent
{
	GENERATED_BODY()

public:
	BUOYANCY_API UBuoyancyFinComponent(const FObjectInitializer& ObjectInitializer);

	/** Length of the fin where it meets the board. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Fin", meta = (ClampMin = "1.0", Units = "cm"))
	float Base = 11.5f;

	/** How far the fin reaches below the board. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Fin", meta = (ClampMin = "1.0", Units = "cm"))
	float Depth = 11.5f;

	/** Angle from vertical of the line from the middle of the base to the tip: 0 is a symmetric outline with the tip over the middle of the base, more is swept back. More rake softens the lift slope. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Fin", meta = (ClampMin = "0.0", ClampMax = "60.0", Units = "Degrees"))
	float Rake = 33.f;

	/** Tilt from vertical, tip outboard (toward starboard for a fin on the centerline). Thrusters run 5 to 9. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Fin", meta = (ClampMin = "0.0", ClampMax = "45.0", Units = "Degrees"))
	float Cant = 0.f;

	/** Angle of the base against the board's axis, positive with the leading edge toward starboard on either side of the board: toe-in is positive on a port fin and negative on a starboard fin. One sign for both sides lets the same setting steer a center fin as a rudder. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Fin", meta = (ClampMin = "-30.0", ClampMax = "30.0", Units = "Degrees"))
	float Toe = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Fin")
	EBuoyancyFinFoil Foil = EBuoyancyFinFoil::Symmetric;

	/** Off leaves the fin in place and drawn, with no force. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Fin")
	bool bEnabled = true;

	/** Material of the built mesh; unset keeps the default surface. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Fin")
	TObjectPtr<UMaterialInterface> Material;

	/** Planform area, cm^2: a rounded outline fills about 72 % of base times depth. Shown as of the last rebuild; the force uses GetArea. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Transient, Category = "Fin")
	float Area = 0.f;

	/** Depth squared over area. The lift slope and the induced drag use twice this: the board is a wall at the fin's root. Shown as of the last rebuild. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Transient, Category = "Fin")
	float AspectRatio = 0.f;

	/** Lift coefficient per radian of angle of attack: Helmbold's low aspect ratio slope with the rake as sweep, on twice the aspect ratio. Shown as of the last rebuild; the force uses GetLiftSlope. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Transient, Category = "Fin")
	float LiftSlope = 0.f;

	/** Planform area from the settings as they are now, cm^2. */
	BUOYANCY_API float GetArea() const;

	/** Depth squared over area, from the settings as they are now. */
	BUOYANCY_API float GetAspectRatio() const;

	/** Lift coefficient per radian of angle of attack, from the settings as they are now. */
	BUOYANCY_API float GetLiftSlope() const;

	/** Normal force coefficient of the fin as a flat plate square to the water, which is what it is past the stall. */
	BUOYANCY_API float GetPlateNormalForce() const;

	/** +1 for a fin starboard of the board's centerline or within a centimeter of it, -1 further to port, from its place in the frame of the simulating component it is attached to: the way cant leans and the curved face points. */
	BUOYANCY_API int32 GetOutboardSign() const;

	/** What toe and cant add to this component's frame: X along the chord, Y the lift normal on the starboard side, Z up the span. */
	BUOYANCY_API FQuat GetFinRotation() const;

	/** Where the force acts, in this component's frame: near the quarter chord of the mid-depth section (taken from a straight rake line, so a little aft of the mesh's), toe and cant applied. */
	BUOYANCY_API FVector GetForcePointLocal() const;

	/** Aspect ratio the lift and the induced drag are computed with: twice the geometric one, the board acting as a mirror. */
	BUOYANCY_API float GetEffectiveAspectRatio() const;

	/** Induced drag coefficient per lift coefficient squared. */
	BUOYANCY_API float GetInducedDragFactor() const;

	/** Angle of attack at which a foiled fin stops lifting, radians, signed toward the fin's +Y normal; zero for a symmetric fin. */
	BUOYANCY_API float GetZeroLiftAngle() const;

	/**
	 * Rebuilds the mesh and the shown numbers from the settings. The force follows a setting changed at runtime, or a
	 * fin moved to the board's other side, without it; the mesh does not.
	 */
	UFUNCTION(BlueprintCallable, Category = "Fin")
	BUOYANCY_API void RebuildFin();

	//~ Begin UActorComponent Interface
	BUOYANCY_API virtual void OnRegister() override;
	//~ End UActorComponent Interface

	//~ Begin UObject Interface
	BUOYANCY_API virtual void Serialize(FArchive& Ar) override;
#if WITH_EDITOR
	BUOYANCY_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif
	//~ End UObject Interface

	// The fixed parts of the model, shared with the force code
	static constexpr float StallAngleDegrees = 18.f;
	static constexpr float ZeroLiftAngleDegrees = 3.f;
	static constexpr float ProfileDragCoefficient = 0.02f;
	static constexpr float OswaldEfficiency = 0.8f;
	static constexpr float PlanformFill = 0.72f;

private:
	// What a mesh is built from
	struct FMeshSource
	{
		float Base = 0.f;
		float Depth = 0.f;
		float Rake = 0.f;
		float Cant = 0.f;
		float Toe = 0.f;
		EBuoyancyFinFoil Foil = EBuoyancyFinFoil::Symmetric;
		int32 OutboardSign = 0;
		TWeakObjectPtr<const UMaterialInterface> Material;

		bool operator==(const FMeshSource& Other) const = default;
	};

	FMeshSource GetMeshSource() const;
	void UpdateDerivedValues();
	void BuildMesh();

	// Half chord of the outline before the rake shears it, cm, at a fraction of the depth
	float HalfChordAt(float DepthFraction) const;

	// What the mesh section was built from; unset (no outboard sign) until a mesh is built. Not saved and not copied.
	FMeshSource BuiltMeshSource;
};
