// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "BindableValue/UAFBindableTypes.h"
#include "Module/UAFMeshTransformComponent.h"
#include "UAF/AnimNodeCore/IUAFNodeComponentCache.h"
#include "UAF/AnimNodeCore/UAFModifierAnimNode.h"
#include "UAF/AnimNodeCore/UAFOverlayModifierAnimNode.h"
#include "UAF/AnimOps/UAFRotationWarpingAnimOp.h"

#include "UAFRotationWarpingNode.generated.h"

#define UE_API UAFANIMNODE_API

/**
 * Turns the character toward a target orientation through its root motion.
 * It scales the clip's own root motion turn so the clip ends facing the target, then a spring closes the error that is left.
 * Clips that do not turn get only the spring.
 */
USTRUCT(DisplayName = "Rotation Warping")
struct FUAFRotationWarpingNodeDesc : public UE::UAF::FUAFOverlayModifierWeightDesc
{
	GENERATED_BODY()

	// DisplayPriority lists these ahead of the alpha properties inherited from FUAFOverlayModifierWeightDesc.
	// Those have no priority, so they keep their declaration order after these.

	/** World space orientation the character turns toward. */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (ShowOnNode, DisplayPriority = 1))
	FBindableQuat TargetOrientation;

	/**
	 * Smoothing time of the critically damped spring that closes the error left after scaling.
	 * The facing trails a target that turns at a steady rate by this long.
	 * Larger is softer, and 0 snaps to the target.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (DisplayPriority = 2, ClampMin = "0.0", ForceUnits = "s"))
	FBindableFloat SpringSmoothingTime = 0.3f;

	/**
	 * How far ahead the clip's root motion is sampled to predict how far it turns on its own.
	 * The predicted turn drives the scaling ratio and both Below Turn gates.
	 * 0 disables prediction, and so scaling.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (DisplayPriority = 3, ClampMin = "0.0", ForceUnits = "s"))
	FBindableFloat TurnPredictionTime = 0.2f;

	/**
	 * Lowest ratio the clip's root motion turn is scaled by.
	 * Keep it above 0 so the clip keeps turning its own way.
	 * The spring closes any error beyond the limit.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (DisplayPriority = 4, ClampMin = "0.0", ForceUnits = "Multiplier"))
	FBindableFloat MinScaleRatio = 0.5f;

	/**
	 * Highest ratio the clip's root motion turn is scaled by.
	 * Caps how much faster than authored the clip may turn.
	 * The spring closes any error beyond the limit.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (DisplayPriority = 5, ClampMin = "0.0", ForceUnits = "Multiplier"))
	FBindableFloat MaxScaleRatio = 1.5f;

	/**
	 * The spring is off while this update's root motion speed is below this.
	 * 0 or less disables the check.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (DisplayPriority = 6, ForceUnits = "CentimetersPerSecond"))
	FBindableFloat DisableSpringBelowSpeed = 1.0f;

	/**
	 * Scaling is off while this update's root motion speed is below this.
	 * 0 or less disables the check.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (DisplayPriority = 7, ForceUnits = "CentimetersPerSecond"))
	FBindableFloat DisableScalingBelowSpeed = 1.0f;

	/**
	 * The spring is off while the clip's predicted turn over Turn Prediction Time is below this.
	 * Then only clips animated to turn get procedural rotation.
	 * 0 or less disables the check, as does having no prediction.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (DisplayPriority = 8, ForceUnits = "Degrees"))
	FBindableFloat DisableSpringBelowTurn = -1.0f;

	/**
	 * Scaling is off while the clip's predicted turn over Turn Prediction Time is below this.
	 * A smaller turn counts as none, so the spring closes the whole error.
	 * Keeps near-straight clips from having their yaw noise amplified.
	 * 0 or less disables the check, though a clip that does not turn is never scaled.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (DisplayPriority = 9, ForceUnits = "Degrees"))
	FBindableFloat DisableScalingBelowTurn = 1.0f;

	// FUAFAnimNodeDesc impl
	UE_API virtual UE::UAF::FUAFAnimNodePtr CreateInstance(UE::UAF::FUAFAnimGraphUpdateContext& Context) const override;

#if WITH_EDITORONLY_DATA
	/**
	 * Converts the Steering settings that load into the _DEPRECATED properties.
	 * Returns nothing when none loaded, so a resaved asset loads without a change.
	 */
	UE_API virtual TInstancedStruct<UE::UAF::FUAFAnimNodeDesc> Upgrade(TConstArrayView<FName> ConnectedInputNames) const override;

	// Imports with deprecated properties included, so Steering's text, such as a pin default or a paste, keeps the settings Upgrade converts.
	UE_API bool ImportTextItem(const TCHAR*& Buffer, int32 PortFlags, UObject* Parent, FOutputDevice* ErrorText);

	/**
	 * Default of the _DEPRECATED properties, which marks one that loaded nothing.
	 * Steering saved only the settings that differ from its defaults.
	 * So a value other than this means the desc was saved as Steering.
	 */
	static constexpr float UnsetSteeringValue = -UE_BIG_NUMBER;

	// Steering's spring half-life, which Upgrade converts to Spring Smoothing Time.
	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "Steering's Procedural Target Time. Upgrade converts it to Spring Smoothing Time."))
	FBindableFloat ProceduralTargetTime_DEPRECATED = UnsetSteeringValue;

	// Steering's speed gate for its spring, which Upgrade folds into Disable Spring Below Speed.
	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "Steering's Disable Additive Below Speed. Upgrade folds it into Disable Spring Below Speed."))
	FBindableFloat DisableAdditiveBelowSpeed_DEPRECATED = UnsetSteeringValue;

	// Steering's speed gate for the whole node, which Upgrade gives to both speed gates.
	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "Steering's Disable Steering Below Speed. Upgrade gives it to Disable Scaling Below Speed and Disable Spring Below Speed."))
	FBindableFloat DisableSteeringBelowSpeed_DEPRECATED = UnsetSteeringValue;
#endif
};

#if WITH_EDITORONLY_DATA
template<>
struct TStructOpsTypeTraits<FUAFRotationWarpingNodeDesc> : TStructOpsTypeTraitsBase2<FUAFRotationWarpingNodeDesc>
{
	enum
	{
		WithImportTextItem = true,
	};
};
#endif

namespace UE::UAF
{
class FRotationWarpingNode : public FUAFModifierAnimNode, public IUAFNodeComponentCaches<FUAFMeshTransformComponent>
{
public:
	UE_API FRotationWarpingNode(FUAFAnimGraphUpdateContext& Context, const FUAFRotationWarpingNodeDesc& InData, const FUAFAnimNodePtr& Child = nullptr);

	virtual void PreUpdate(FUAFAnimGraphUpdateContext& Context) override;
	virtual void PostUpdate(FUAFAnimGraphUpdateContext& Context) override;

#if UAF_TRACE_ENABLED
	virtual FString GetDebugName() const override;
	virtual UStruct* GetDebugStruct() const override;
#endif

protected:
	// Finds the clip's root motion and timeline again, because a transition can change which clip is newest.
	void RefreshPredictionSource();

	const FUAFRotationWarpingNodeDesc& Data;

	FUAFRotationWarpingAnimOp RotationWarpingAnimOp;

	FUAFOverlayModifierWeight OverlayWeight;
};
}

#undef UE_API
