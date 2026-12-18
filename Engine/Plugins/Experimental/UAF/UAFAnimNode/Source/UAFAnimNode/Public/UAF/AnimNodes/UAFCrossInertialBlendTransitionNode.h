// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AlphaBlend.h"
#include "BindableValue/UAFBindableTypes.h"
#include "UAF/AnimNodeCore/UAFAnimNode.h"
#include "UAF/AnimNodeCore/UAFTransitionDesc.h"
#include "UAF/AnimNodes/UAFTimedTransitionNode.h"
#include "UAF/AnimOpCore/UAFAnimOpTuple.h"
#include "UAF/AnimOps/UAFBlendTwoAnimOp.h"
#include "UAF/AnimOps/UAFCrossInertialFilterAnimOp.h"
#include "UAF/AnimOps/UAFLoadPoseAnimOp.h"
#include "UAF/AnimOps/UAFStorePoseAnimOp.h"
#include "UAF/ValueRuntime/PoseValueBundleSnapshot.h"

#include "UAFCrossInertialBlendTransitionNode.generated.h"

/**
 * Cross inertial blend transition settings.
 * The transition evaluates the source and the target for the whole blend, like a cross fade.
 * It swaps the high frequency motion of the source for that of the target, then cross fades from the filtered source to the target.
 * Motion slower than the filter cut off is cross faded, and faster motion comes from the target alone, as in inertialization.
 * The filter keeps the detail a cross fade loses when the source and target are out of sync.
 * The output stays closer to the blended poses than inertialization does.
 * Curves and other attributes are cross faded.
 * It costs about the same as a cross fade, plus a spring update per bone.
 */
USTRUCT(DisplayName = "Cross Inertial Blend Transition")
struct FUAFCrossInertialBlendTransitionDesc : public UE::UAF::FUAFTransitionDesc
{
	GENERATED_BODY()

	/**
	 * Duration of the transition in seconds.
	 * Zero or less switches to the target at once.
	 * A bound value is read when the transition starts.
	 */
	UPROPERTY(EditAnywhere, Category = Properties)
	FBindableFloat Duration = 0.25f;

	/** Curve that maps the transition time to the target weight. */
	UPROPERTY(EditAnywhere, Category = Properties)
	EAlphaBlendOption BlendOption = UE::Anim::DefaultBlendOption;

	/** How the phase of the target syncs to the source. */
	UPROPERTY(EditAnywhere, Category = Properties)
	UE::UAF::EUAFTimedTransitionPhaseSync PhaseSync = UE::UAF::EUAFTimedTransitionPhaseSync::None;

	/**
	 * Scales the smoothing time of the low-pass filter springs.
	 * At 1, the filter cut off is at a period of about half the duration.
	 * At 0, the transition is a cross fade.
	 * Large values approach cubic inertialization over the duration.
	 * A bound value is read when the transition starts.
	 */
	UPROPERTY(EditAnywhere, Category = Properties, meta = (ClampMin = "0", UIMin = "0", UIMax = "4"))
	FBindableFloat SmoothingTimeScale = 1.0f;

	// FUAFTransitionDesc impl
	virtual UE::UAF::FUAFAnimNodePtr CreateInstance(UE::UAF::FUAFAnimGraphUpdateContext& Context, UE::UAF::FUAFAnimNodePtr Source, UE::UAF::FUAFAnimNodePtr Target) const override;
	virtual float GetDuration(UE::UAF::FUAFAnimGraphUpdateContext& Context) const override { return Duration.GetValue(Context.GetVariablesOwner()); }
};

namespace UE::UAF
{
	/** Instance data for a cross inertial blend transition. */
	class FCrossInertialBlendTransitionNode : public FUAFTimedTransitionNode
	{
	public:
		UAF_DECLARE_ANIMNODE(FCrossInertialBlendTransitionNode)

		/**
		 * Smoothing time of the springs per second of duration at a smoothing time scale of 1.
		 * It puts the filter cut off at a period of about half the duration.
		 * The springs are critically damped with strength W0 = 2 / SmoothingTime, so each spring is a low pass filter with a double real pole at -W0.
		 * Its -3 dB cut off is Wc = W0 * sqrt(sqrt(2) - 1), about 0.6436 * W0.
		 * A cut off period of Duration / 2 needs Wc = 4 * pi / Duration.
		 * So SmoothingTime = 2 / W0 = sqrt(sqrt(2) - 1) / (2 * pi) * Duration, about 0.1024 * Duration.
		 * The extra velocity damping over the blend lowers the cut off to a period of about 0.52 to 0.57 times the duration.
		 */
		static constexpr float SmoothingTimePerDuration = 0.1024f;

		explicit FCrossInertialBlendTransitionNode(EForceInit) : FUAFTimedTransitionNode(ForceInit) {}

		/**
		 * Creates a transition from InSource to InTarget.
		 * At least one of InSource and InTarget must be set.
		 * Without both, or with InDuration zero or less, the node installs no ops.
		 * The smoothing time of the springs is InSmoothingTimeScale times SmoothingTimePerDuration times InDuration.
		 * A negative scale is clamped to zero.
		 */
		FCrossInertialBlendTransitionNode(
			FUAFAnimGraphUpdateContext& Context,
			FUAFAnimNodePtr InSource,
			FUAFAnimNodePtr InTarget,
			float InDuration,
			EAlphaBlendOption InBlendOption,
			EUAFTimedTransitionPhaseSync InPhaseSync = EUAFTimedTransitionPhaseSync::None,
			float InSmoothingTimeScale = 1.0f);

		// FUAFAnimNode impl
		virtual void NetSerialize(FUAFNetArchive& NetAr) override;
		virtual void PostNetSerialize(FUAFAnimGraphUpdateContext& Context) override;
		virtual void PreUpdate(FUAFAnimGraphUpdateContext& Context) override;

#if UAF_TRACE_ENABLED
		virtual FString GetDebugName() const override;
		virtual UStruct* GetDebugStruct() const override;
#endif

	private:
		// Points the ops at the target snapshot, sets the cross fade blend option and weight, and installs the ops.
		void SetUpAnimOps();

		// The filter op consumes the target, so the target is stored and loaded once for the filter and once for the cross fade.
		FPoseValueBundleSnapshot TargetPose;

		static constexpr int32 StoreTargetOp = 0;
		static constexpr int32 LoadFilterTargetOp = 1;
		static constexpr int32 FilterOp = 2;
		static constexpr int32 LoadBlendTargetOp = 3;
		static constexpr int32 BlendOp = 4;
		TUAFAnimOpTuple<
			FUAFStorePoseAnimOp,
			FUAFLoadPoseAnimOp,
			FUAFCrossInertialFilterAnimOp,
			FUAFLoadPoseAnimOp,
			FUAFBlendTwoAnimOp> AnimOps;
	};
}

