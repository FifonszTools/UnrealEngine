// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UAF/AnimNodes/UAFRotationWarpingNode.h"

#include "EngineLogs.h"
#include "HAL/PlatformMisc.h"
#include "Math/SpringMath.h"
#include "Math/UnrealMathUtility.h"
#include "Module/UAFMeshTransformComponent.h"
#include "UAF/AnimNodes/IUAFAnimNodeTimeline.h"
#include "UAF/AnimNodes/IUAFRootMotionProvider.h"
#include "UAF/AnimNodes/UAFRootTransform.h"
#include "UAF/AnimOps/UAFWarpingAnimOpUtils.h"

#include <cmath>
#include <limits>

UE::UAF::FUAFAnimNodePtr FUAFRotationWarpingNodeDesc::CreateInstance(UE::UAF::FUAFAnimGraphUpdateContext& Context) const
{
	return UE::UAF::MakeAnimNode<UE::UAF::FRotationWarpingNode>(Context, *this);
}

#if WITH_EDITORONLY_DATA
namespace UE::UAF::RotationWarping::Private
{
// Steering's defaults, which a Steering save left out.
static constexpr float SteeringProceduralTargetTime = 0.2f;
static constexpr float SteeringDisableAdditiveBelowSpeed = -1.0f;
static constexpr float SteeringDisableSteeringBelowSpeed = 1.0f;

[[nodiscard]] static bool IsSteeringValueSet(const FBindableFloat& Value)
{
	return Value.HasBinding() || Value.GetConstantValue() != FUAFRotationWarpingNodeDesc::UnsetSteeringValue;
}

// A saved binding leaves its constant out too when that constant was Steering's default.
[[nodiscard]] static FBindableFloat WithSteeringDefault(const FBindableFloat& Value, float SteeringDefault)
{
	FBindableFloat Result = Value;
	if (Result.GetConstantValue() == FUAFRotationWarpingNodeDesc::UnsetSteeringValue)
	{
		Result.SetConstantValue(SteeringDefault);
	}
	return Result;
}
}

TInstancedStruct<UE::UAF::FUAFAnimNodeDesc> FUAFRotationWarpingNodeDesc::Upgrade(TConstArrayView<FName> ConnectedInputNames) const
{
	using namespace UE::UAF;
	using namespace UE::UAF::RotationWarping::Private;

	// The settings Steering and Rotation Warping share load by name or through a property redirect.
	// Steering at its defaults also matches Rotation Warping's defaults, apart from a 0.29 second smoothing time becoming 0.3.
	if (!IsSteeringValueSet(ProceduralTargetTime_DEPRECATED)
		&& !IsSteeringValueSet(DisableAdditiveBelowSpeed_DEPRECATED)
		&& !IsSteeringValueSet(DisableSteeringBelowSpeed_DEPRECATED))
	{
		return TInstancedStruct<FUAFAnimNodeDesc>();
	}

	const FBindableFloat HalfLife = WithSteeringDefault(ProceduralTargetTime_DEPRECATED, SteeringProceduralTargetTime);
	const FBindableFloat AdditiveGate = WithSteeringDefault(DisableAdditiveBelowSpeed_DEPRECATED, SteeringDisableAdditiveBelowSpeed);
	const FBindableFloat SteeringGate = WithSteeringDefault(DisableSteeringBelowSpeed_DEPRECATED, SteeringDisableSteeringBelowSpeed);

	FUAFRotationWarpingNodeDesc Upgraded = *this;
	Upgraded.ProceduralTargetTime_DEPRECATED = UnsetSteeringValue;
	Upgraded.DisableAdditiveBelowSpeed_DEPRECATED = UnsetSteeringValue;
	Upgraded.DisableSteeringBelowSpeed_DEPRECATED = UnsetSteeringValue;

	// A binding carries over as it is, so a variable that gave a half-life now gives a smoothing time.
	Upgraded.SpringSmoothingTime = HalfLife;
	Upgraded.SpringSmoothingTime.SetConstantValue(SpringMath::HalfLifeToSmoothingTime(HalfLife.GetConstantValue()));

	// Steering's whole-node gate held back scaling as well as the spring.
	Upgraded.DisableScalingBelowSpeed = SteeringGate;

	// Steering's spring needed the speed to pass both gates, and Rotation Warping's spring has one.
	// A negative additive gate never closed, so the steering gate carries over alone.
	// Otherwise the higher constant wins, and a bound additive gate keeps its binding.
	FBindableFloat SpringGate = AdditiveGate.HasBinding() ? AdditiveGate : SteeringGate;
	const float AdditiveConstant = AdditiveGate.GetConstantValue();
	const float SteeringConstant = SteeringGate.GetConstantValue();
	if (AdditiveConstant >= 0.0f)
	{
		// The additive gate was strict and Rotation Warping's gate passes at equality, so a winning additive gate moves just above itself.
		// At 0 that still stops the spring while the character stands still.
		// A large gate moves by at least one float step, which the small step alone would round away.
		const float StrictAdditiveGate = FMath::Max(AdditiveConstant + UE_KINDA_SMALL_NUMBER, std::nextafter(AdditiveConstant, std::numeric_limits<float>::max()));
		SpringGate.SetConstantValue(AdditiveConstant >= SteeringConstant ? StrictAdditiveGate : SteeringConstant);
	}
	else
	{
		SpringGate.SetConstantValue(SteeringConstant);
	}
	Upgraded.DisableSpringBelowSpeed = SpringGate;

	// One bindable gate cannot take the higher of a binding and a constant, so a bound gate can now open the spring below the other gate.
	// A bound steering gate past an unbound negative additive gate is exact, since that additive gate never closed.
	if (IsSteeringValueSet(DisableAdditiveBelowSpeed_DEPRECATED) && IsSteeringValueSet(DisableSteeringBelowSpeed_DEPRECATED)
		&& (AdditiveGate.HasBinding() || (SteeringGate.HasBinding() && AdditiveConstant >= 0.0f)))
	{
		UE_LOGF(LogAnimation, Warning, "A Steering node upgraded to Rotation Warping had both speed gates set and one of them bound. Its Disable Spring Below Speed keeps the binding but no longer also applies the other gate, so check that the bound value never falls below %.2f cm/s.", SpringGate.GetConstantValue());
	}

	return TInstancedStruct<FUAFAnimNodeDesc>::Make<FUAFRotationWarpingNodeDesc>(MoveTemp(Upgraded));
}

bool FUAFRotationWarpingNodeDesc::ImportTextItem(const TCHAR*& Buffer, int32 PortFlags, UObject* Parent, FOutputDevice* ErrorText)
{
	// Skip the native callback to avoid recursion.
	const TCHAR* Result = StaticStruct()->ImportText(Buffer, this, Parent, PortFlags | PPF_UseDeprecatedProperties, ErrorText, StaticStruct()->GetName(), /*bAllowNativeOverride*/ false);
	if (Result == nullptr)
	{
		return false;
	}

	Buffer = Result;
	return true;
}
#endif // WITH_EDITORONLY_DATA

namespace UE::UAF
{
FRotationWarpingNode::FRotationWarpingNode(FUAFAnimGraphUpdateContext& Context, const FUAFRotationWarpingNodeDesc& InData, const FUAFAnimNodePtr& Child)
	: FUAFModifierAnimNode(Context)
	, Data(InData)
{
	InitializeAs<FRotationWarpingNode>(Context);
	InitializeModifier(Context, InData, Child);

	OverlayWeight.Initialize(Context, InData);

	// In Curve mode the weight is only known during evaluation, so the AnimOp reads the attribute off the pose.
	if (OverlayWeight.IsWeightEvaluationOnly())
	{
		RotationWarpingAnimOp.bUseAlphaAttribute = true;
		RotationWarpingAnimOp.AlphaAttributeName = OverlayWeight.GetAlphaAttributeName();
	}

	SetPostAnimOp(&RotationWarpingAnimOp);

	RefreshPredictionSource();
}

#if UAF_TRACE_ENABLED
FString FRotationWarpingNode::GetDebugName() const
{
	static FString NodeName("Rotation Warping");
	return NodeName;
}

UStruct* FRotationWarpingNode::GetDebugStruct() const
{
	return FUAFRotationWarpingNodeDesc::StaticStruct();
}
#endif // UAF_TRACE_ENABLED

void FRotationWarpingNode::RefreshPredictionSource()
{
	// The root motion and the timeline come from the same clip.
	// A blend that reports its own timeline would otherwise wrap the prediction at the blend's duration.
	RotationWarpingAnimOp.RootMotionProvider = nullptr;
	RotationWarpingAnimOp.Timeline = nullptr;
	if (const FUAFAnimNodePtr& ChildNode = GetChild(); ChildNode.IsValid())
	{
		static_cast<void>(Warping::FindPredictionSource(*ChildNode, RotationWarpingAnimOp.RootMotionProvider, RotationWarpingAnimOp.Timeline));
	}
}

void FRotationWarpingNode::PreUpdate(FUAFAnimGraphUpdateContext& Context)
{
	FUAFAssetInstance* VariablesOwner = Context.GetVariablesOwner();
	FUAFRotationWarpingAnimOp& AnimOp = RotationWarpingAnimOp;

	AnimOp.Alpha = OverlayWeight.Update(Context, Data);
	AnimOp.TargetOrientation = Data.TargetOrientation.GetValue(VariablesOwner);
	AnimOp.RootBoneTransform = GetRootTransformWorld(Context, GetCachedComponent<FUAFMeshTransformComponent>());
	AnimOp.DisableScalingBelowSpeed = Data.DisableScalingBelowSpeed.GetValue(VariablesOwner);
	AnimOp.DisableScalingBelowTurn = Data.DisableScalingBelowTurn.GetValue(VariablesOwner);
	AnimOp.DisableSpringBelowSpeed = Data.DisableSpringBelowSpeed.GetValue(VariablesOwner);
	AnimOp.DisableSpringBelowTurn = Data.DisableSpringBelowTurn.GetValue(VariablesOwner);

	// Bound values skip the properties' ClampMin.
	// A negative ratio would reverse the clip's turn, and a Min above Max would invert the clamp.
	AnimOp.TurnPredictionTime = FMath::Max(Data.TurnPredictionTime.GetValue(VariablesOwner), 0.0f);
	AnimOp.SpringSmoothingTime = FMath::Max(Data.SpringSmoothingTime.GetValue(VariablesOwner), 0.0f);
	AnimOp.MinScaleRatio = FMath::Max(Data.MinScaleRatio.GetValue(VariablesOwner), 0.0f);
	AnimOp.MaxScaleRatio = FMath::Max(Data.MaxScaleRatio.GetValue(VariablesOwner), AnimOp.MinScaleRatio);

	// In Curve mode Alpha holds the full weight that mode reports, which would read as warping at full strength.
	// The AnimOp traces the weight it reads instead.
	if (!OverlayWeight.IsWeightEvaluationOnly())
	{
		UAF_TRACE_ANIM_VALUE(Context.GetDebugContext(), GetDebugInstanceId(), "OverlayWeight", AnimOp.Alpha);
	}

	FUAFAnimNode::PreUpdate(Context);
}

void FRotationWarpingNode::PostUpdate(FUAFAnimGraphUpdateContext& Context)
{
	SCOPED_NAMED_EVENT(UAFRotationWarpingNode_PostUpdate, FColor::Red);

	FUAFAnimNode::PostUpdate(Context);

	RotationWarpingAnimOp.DeltaTime = Context.GetDeltaTime();
	RefreshPredictionSource();
}
}
