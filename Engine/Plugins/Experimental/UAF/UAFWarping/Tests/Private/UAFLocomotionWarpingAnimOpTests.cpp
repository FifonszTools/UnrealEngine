// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHarness.h"

#include "Animation/AnimRootMotionProvider.h"
#include "Animation/BuiltInAttributeTypes.h"
#include "Animation/Skeleton.h"
#include "AnimNode/UAFLocomotionWarpingNode.h"
#include "AnimOps/UAFLocomotionWarpingAnimOp.h"
#include "Misc/MemStack.h"
#include "ReferenceSkeleton.h"
#include "UAF/AbstractSkeleton/AbstractSkeletonLabelBinding.h"
#include "UAF/AbstractSkeleton/AbstractSkeletonSetBinding.h"
#include "UAF/AbstractSkeleton/AbstractSkeletonSetCollection.h"
#include "UAF/AnimOpCore/UAFAnimOpValueEvaluator.h"
#include "UAF/ValueRuntime/AttributeMappingKey.h"
#include "UAF/ValueRuntime/PoseValueBundle.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#include <catch2/catch_test_macros.hpp>

namespace UE::UAF::LocomotionWarpingAnimOpTests
{
static constexpr float DeltaTime = 1.0f / 30.0f;
static constexpr double Tolerance = 1.e-3;
static const FName AlphaCurveName("LocomotionWarpingAlpha");

// 300 cm/s along X at the test delta time.
static const FVector IncomingRootMotion(10.0, 0.0, 0.0);
static constexpr float IncomingRootMotionSpeed = 300.0f;

// One bent leg under a pelvis, with an IK foot under an IK foot root, placed in component space.
static const FVector PelvisLocation(0.0, 0.0, 85.0);
static const FVector ThighLocation(0.0, 10.0, 80.0);
static const FVector CalfLocation(25.0, 10.0, 40.0);
static const FVector FootLocation(20.0, 10.0, 0.0);

// A one leg skeleton whose set carries the root motion attribute and an alpha curve.
// The pose is local space, and the bones are placed so their component space matches the constants above.
// Pushing a pose allocates from the thread's MemStack, so callers hold an FMemMark.
struct FLegPoseFixture
{
	int32 LOD = 0;

	TStrongObjectPtr<UAbstractSkeletonSetCollection> SetCollection;
	TStrongObjectPtr<USkeleton> Skeleton;
	TStrongObjectPtr<UAbstractSkeletonSetBinding> Binding;
	TStrongObjectPtr<UAbstractSkeletonLabelBinding> LabelBinding;
	TUniquePtr<FUAFAnimOpValueEvaluator> Evaluator;

	struct FResult
	{
		FVector IKFootLocation = FVector::ZeroVector;
		FVector PelvisLocation = FVector::ZeroVector;
		FTransform RootMotion = FTransform::Identity;
	};

	bool Setup()
	{
		SetCollection.Reset(NewObject<UAbstractSkeletonSetCollection>(GetTransientPackage(), NAME_None, RF_Transient));
		Skeleton.Reset(NewObject<USkeleton>(GetTransientPackage(), NAME_None, RF_Transient));

		{
			FReferenceSkeletonModifier Modifier(Skeleton.Get());
			Modifier.Add(FMeshBoneInfo("root", TEXT("root"), INDEX_NONE), FTransform::Identity);
			Modifier.Add(FMeshBoneInfo("pelvis", TEXT("pelvis"), 0), FTransform::Identity);
			Modifier.Add(FMeshBoneInfo("thigh_l", TEXT("thigh_l"), 1), FTransform::Identity);
			Modifier.Add(FMeshBoneInfo("calf_l", TEXT("calf_l"), 2), FTransform::Identity);
			Modifier.Add(FMeshBoneInfo("foot_l", TEXT("foot_l"), 3), FTransform::Identity);
			Modifier.Add(FMeshBoneInfo("ik_foot_root", TEXT("ik_foot_root"), 0), FTransform::Identity);
			Modifier.Add(FMeshBoneInfo("ik_foot_l", TEXT("ik_foot_l"), 5), FTransform::Identity);
		}

		Binding.Reset(NewObject<UAbstractSkeletonSetBinding>(GetTransientPackage(), NAME_None, RF_Transient));
		Binding->SetSetCollection(SetCollection.Get());
		if (!Binding->SetSkeleton(Skeleton.Get()))
		{
			return false;
		}

		for (const FName BoneName : { FName("root"), FName("pelvis"), FName("thigh_l"), FName("calf_l"), FName("foot_l"), FName("ik_foot_root"), FName("ik_foot_l") })
		{
			Binding->AddBoneToSet(BoneName, FUAFSetGuid());
		}
		Binding->AddAttributeToSet(UE::Anim::IAnimRootMotionProvider::AttributeName, FTransformAnimationAttribute::StaticStruct(), FUAFSetGuid());
		Binding->AddAttributeToSet(AlphaCurveName, FFloatAnimationAttribute::StaticStruct(), FUAFSetGuid());

		LabelBinding.Reset(NewObject<UAbstractSkeletonLabelBinding>(GetTransientPackage(), NAME_None, RF_Transient));

		TOptional<FUAFAnimOpValueEvaluationContext> RootContext = FUAFAnimOpValueEvaluationContext::Create(Binding.Get(), LabelBinding.Get(), nullptr, NAME_None);
		if (!RootContext.IsSet())
		{
			return false;
		}

		Evaluator = MakeUnique<FUAFAnimOpValueEvaluator>(nullptr, MoveTemp(*RootContext), LOD);
		return true;
	}

	// Evaluates InAnimOp over the leg pose carrying InRootMotion and the alpha curve, then pops the pose.
	FResult Evaluate(FUAFAnimOp& InAnimOp, const FTransform& InRootMotion, float InAlphaCurve = 1.0f)
	{
		FPoseValueBundleStack Bundle(Evaluator->GetActiveNamedSet());
		Bundle.InitPoseWithValueSpace(FValueSpace(EValueSpaceType::Local));
		Evaluator->GetEvaluationStack().Push(FPoseValueBundleCoWRef::MakeFrom(MoveTemp(Bundle)));

		SetBone("root", FTransform::Identity);
		SetBone("pelvis", FTransform(PelvisLocation));
		SetBone("thigh_l", FTransform(ThighLocation - PelvisLocation));
		SetBone("calf_l", FTransform(CalfLocation - ThighLocation));
		SetBone("foot_l", FTransform(FootLocation - CalfLocation));
		SetBone("ik_foot_root", FTransform::Identity);
		SetBone("ik_foot_l", FTransform(FootLocation));
		SetRootMotion(InRootMotion);
		SetCurve(AlphaCurveName, InAlphaCurve);

		InAnimOp.EvaluateValues(*Evaluator);

		FResult Result;
		Result.IKFootLocation = GetBone("ik_foot_l").GetLocation();
		Result.PelvisLocation = GetBone("pelvis").GetLocation();
		Result.RootMotion = GetRootMotion();
		static_cast<void>(Evaluator->GetEvaluationStack().Pop());
		return Result;
	}

private:
	[[nodiscard]] FPoseValueBundle& GetPose()
	{
		return FPoseValueBundle::AsMutable(*Evaluator->GetEvaluationStack().PeekMutable());
	}

	void SetBone(FName InName, const FTransform& InValue)
	{
		TBoundValueMap<FBoneTransformAnimationAttribute>* Bones = GetPose().FindBoneTransforms();
		check(Bones != nullptr);
		Bones->SetValue(Bones->GetTypedSet().FindIndex(InName), FBoneTransformAnimationAttribute{ InValue });
	}

	[[nodiscard]] FTransform GetBone(FName InName)
	{
		TBoundValueMap<FBoneTransformAnimationAttribute>* Bones = GetPose().FindBoneTransforms();
		check(Bones != nullptr);
		return Bones->GetValue(Bones->GetTypedSet().FindIndex(InName)).Value;
	}

	void SetCurve(FName InName, float InValue)
	{
		TBoundValueMap<FFloatAnimationAttribute>* FloatCurves = GetPose().FindFloatCurves();
		check(FloatCurves != nullptr);
		FloatCurves->SetValue(FloatCurves->GetTypedSet().FindIndex(InName), FFloatAnimationAttribute{ InValue });
	}

	[[nodiscard]] TBoundValueMap<FTransformAnimationAttribute>* FindRootMotionMap()
	{
		TBoundValueMap<FTransformAnimationAttribute>* Transforms = GetPose().GetBoundValueMaps().Find<FTransformAnimationAttribute>(FAttributeMappingKey::MakeFromTo<FTransformAnimationAttribute>());
		check(Transforms != nullptr);
		return Transforms;
	}

	void SetRootMotion(const FTransform& InValue)
	{
		TBoundValueMap<FTransformAnimationAttribute>* Map = FindRootMotionMap();
		Map->SetValue(Map->GetTypedSet().FindIndex(UE::Anim::IAnimRootMotionProvider::AttributeName), FTransformAnimationAttribute{ InValue });
	}

	[[nodiscard]] FTransform GetRootMotion()
	{
		TBoundValueMap<FTransformAnimationAttribute>* Map = FindRootMotionMap();
		return Map->GetValue(Map->GetTypedSet().FindIndex(UE::Anim::IAnimRootMotionProvider::AttributeName)).Value;
	}
};

[[nodiscard]] static FUAFLocomotionWarpingNodeDesc MakeDesc()
{
	FUAFLocomotionWarpingNodeDesc Desc;
	Desc.PelvisBone = "pelvis";
	Desc.IKFootRootBone = "ik_foot_root";
	Desc.Legs.Add({ "thigh_l", "calf_l", "foot_l", "ik_foot_l" });
	return Desc;
}

// Configures an AnimOp as the node would, with the character moving at InTrajectorySpeed and no stride clamp.
static void Configure(FUAFLocomotionWarpingAnimOp& AnimOp, const FUAFLocomotionWarpingNodeDesc& InDesc, float InTrajectorySpeed)
{
	AnimOp.SharedData = &InDesc;
	AnimOp.DeltaTime = DeltaTime;
	AnimOp.GlobalAlpha = 1.0f;
	AnimOp.bHasTrajectory = true;
	AnimOp.TrajectorySpeed = InTrajectorySpeed;
	AnimOp.StrideScaleModifier = FInputClampConstants();
	AnimOp.PelvisIKFootSolver = InDesc.PelvisIKFootSolver;
	AnimOp.StrideScaleModifierState.Reinitialize();
}

// Where the IK foot lands for a stride scale, measured from the point under the thigh.
[[nodiscard]] static FVector WarpedFoot(float InStrideScale)
{
	const FVector ScaleOrigin(ThighLocation.X, FootLocation.Y, FootLocation.Z);
	return ScaleOrigin + (FootLocation - ScaleOrigin) * InStrideScale;
}

// A travel direction at InDegrees from X, around Z.
[[nodiscard]] static FVector TravelDirection(float InDegrees)
{
	return FQuat(FVector::UpVector, FMath::DegreesToRadians(InDegrees)).RotateVector(FVector::ForwardVector);
}
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.StrideScalesFootAndRootMotionBySpeedRatio", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 0.5f);

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());
	const FLegPoseFixture::FResult Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));

	CHECK(FMath::IsNearlyEqual(AnimOp.StrideScale, 0.5f, 1.e-3f));
	CHECK(Result.RootMotion.GetTranslation().Equals(IncomingRootMotion * 0.5, Tolerance));
	CHECK(Result.IKFootLocation.Equals(WarpedFoot(0.5f), Tolerance));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.StrideClampSkipsTheNeutralFallback", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 0.5f);
	AnimOp.StrideScaleModifier.bClampResult = true;
	AnimOp.StrideScaleModifier.ClampMin = 1.2f;
	AnimOp.StrideScaleModifier.ClampMax = 2.0f;

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());

	// With a speed ratio the clamp applies.
	Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));
	CHECK(FMath::IsNearlyEqual(AnimOp.StrideScale, 1.2f, 1.e-3f));

	// Without a trajectory there is no ratio to clamp, so the stride is left alone.
	AnimOp.bHasTrajectory = false;
	Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));
	CHECK(FMath::IsNearlyEqual(AnimOp.StrideScale, 1.0f, 1.e-3f));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.AlphaZeroLeavesPoseAndRootMotion", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 0.5f);
	AnimOp.GlobalAlpha = 0.0f;

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());
	const FLegPoseFixture::FResult Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));

	CHECK(Result.RootMotion.GetTranslation().Equals(IncomingRootMotion, Tolerance));
	CHECK(Result.IKFootLocation.Equals(FootLocation, Tolerance));
	CHECK(Result.PelvisLocation.Equals(PelvisLocation, Tolerance));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.ZeroStrideAlphaLeavesStrideWhileStrafeRuns", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 0.5f);
	AnimOp.StrideAlpha = 0.0f;
	AnimOp.StrafeInterpSpeed = 0.0f;
	AnimOp.StrafeDirectionWorld = TravelDirection(60.0f);
	AnimOp.bHasStrafeDirection = true;

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());
	const FLegPoseFixture::FResult Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));

	// The root motion keeps its length and turns toward the travel direction.
	CHECK(FMath::IsNearlyEqual(Result.RootMotion.GetTranslation().Size(), IncomingRootMotion.Size(), Tolerance));
	CHECK(Result.RootMotion.GetTranslation().GetSafeNormal().Equals(TravelDirection(60.0f), Tolerance));
	CHECK(FMath::IsNearlyEqual(FMath::RadiansToDegrees(AnimOp.StrafeAngleRad), 60.0f, 1.e-2f));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.StrafeTurnsAboutTheWarpPlaneNormal", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed);
	AnimOp.StrideAlpha = 0.0f;
	AnimOp.StrafeInterpSpeed = 0.0f;

	// The warp plane is tilted about X, so the root motion along X still lies in it.
	// The travel direction is 60 degrees round from X within that plane.
	const FVector Normal = FQuat(FVector::ForwardVector, FMath::DegreesToRadians(20.0f)).RotateVector(FVector::UpVector);
	const FVector Travel = FQuat(Normal, FMath::DegreesToRadians(60.0f)).RotateVector(FVector::ForwardVector);
	AnimOp.WarpPlaneNormal = Normal;
	AnimOp.StrafeDirectionWorld = Travel;
	AnimOp.bHasStrafeDirection = true;

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());
	const FLegPoseFixture::FResult Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));

	CHECK(FMath::IsNearlyEqual(FMath::RadiansToDegrees(AnimOp.StrafeAngleRad), 60.0f, 1.e-2f));
	CHECK(Result.RootMotion.GetTranslation().Equals(Travel * IncomingRootMotion.Size(), Tolerance));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.PelvisMovesOnlyAlongTheWarpPlaneNormal", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 2.0f);

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());

	// A long stride puts the foot out of reach ahead of the hip, and the pelvis drops rather than leaning forward.
	FLegPoseFixture::FResult Result;
	for (int32 Update = 0; Update < 10; ++Update)
	{
		Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));
	}
	CHECK(Result.PelvisLocation.Z < PelvisLocation.Z - 0.1);
	CHECK(FMath::IsNearlyEqual(Result.PelvisLocation.X, PelvisLocation.X, Tolerance));
	CHECK(FMath::IsNearlyEqual(Result.PelvisLocation.Y, PelvisLocation.Y, Tolerance));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.MissingCurveAttributeFadesOut", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 0.5f);
	AnimOp.bUseAlphaAttribute = true;
	AnimOp.AlphaAttributeName = "NoSuchAttribute";

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());
	const FLegPoseFixture::FResult Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));

	CHECK(Result.RootMotion.GetTranslation().Equals(IncomingRootMotion, Tolerance));
	CHECK(Result.IKFootLocation.Equals(FootLocation, Tolerance));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.CurveAttributeDrivesTheAlpha", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 0.5f);
	AnimOp.bUseAlphaAttribute = true;
	AnimOp.AlphaAttributeName = AlphaCurveName;

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());
	const FLegPoseFixture::FResult Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion), 0.5f);

	// Half the alpha takes the stride scale halfway from 1 to 0.5.
	CHECK(Result.RootMotion.GetTranslation().Equals(IncomingRootMotion * 0.75, Tolerance));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.WeightsToZeroLetPelvisSettle", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 2.0f);

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());

	// A long stride puts the foot out of reach, so the pelvis pulls down.
	static_cast<void>(Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion)));
	REQUIRE_FALSE(AnimOp.PelvisIKFootSolver.PelvisAdjustmentInterp.GetPosition().IsNearlyZero(UE_KINDA_SMALL_NUMBER));

	// With every weight gone the pelvis keeps easing back rather than snapping to the animated height.
	AnimOp.GlobalAlpha = 0.0f;
	const FLegPoseFixture::FResult Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));
	CHECK_FALSE(Result.PelvisLocation.Equals(PelvisLocation, Tolerance));
	CHECK(Result.RootMotion.GetTranslation().Equals(IncomingRootMotion, Tolerance));

	// Then it settles at the animated height.
	FLegPoseFixture::FResult Settled = Result;
	for (int32 Update = 0; Update < 300; ++Update)
	{
		Settled = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));
	}
	CHECK(Settled.PelvisLocation.Equals(PelvisLocation, Tolerance));
	CHECK(AnimOp.PelvisIKFootSolver.PelvisAdjustmentInterp.GetPosition().IsNearlyZero(UE_KINDA_SMALL_NUMBER));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.LODGapResetsWarpState", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 0.5f);
	AnimOp.LODThreshold = 0;

	// State left over from warping before the LOD rose.
	AnimOp.StrafeAngleRad = 1.0f;
	AnimOp.StrafeTargetAngleRad = 1.0f;
	AnimOp.bHasStrafeTarget = true;
	AnimOp.Curvature = 0.01f;
	AnimOp.ArcOffsetAmount = 0.5f;
	AnimOp.StrideScale = 0.5f;
	AnimOp.ConsistencyWeight = 0.2f;
	AnimOp.bHasWarpState = true;
	AnimOp.TargetCurvature = 0.01f;
	AnimOp.StrafeDirectionWorld = TravelDirection(60.0f);
	AnimOp.bHasStrafeDirection = true;

	FLegPoseFixture Fixture;
	Fixture.LOD = 1;
	REQUIRE(Fixture.Setup());
	const FLegPoseFixture::FResult Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));

	CHECK(Result.RootMotion.GetTranslation().Equals(IncomingRootMotion, Tolerance));
	CHECK(AnimOp.bWasSkippedLastEvaluation);
	CHECK(AnimOp.StrafeAngleRad == 0.0f);
	CHECK(AnimOp.StrafeTargetAngleRad == 0.0f);
	CHECK_FALSE(AnimOp.bHasStrafeTarget);
	CHECK(AnimOp.Curvature == 0.0f);
	CHECK(AnimOp.ArcOffsetAmount == 0.0f);
	CHECK(AnimOp.StrideScale == 1.0f);
	CHECK(AnimOp.ConsistencyWeight == 1.0f);
	CHECK_FALSE(AnimOp.bHasWarpState);

	// The node skips the trajectory on the first update back, so the samples from before the gap must not be warped toward.
	CHECK_FALSE(AnimOp.bHasTrajectory);
	CHECK(AnimOp.TrajectorySpeed == 0.0f);
	CHECK(AnimOp.TargetCurvature == 0.0f);
	CHECK_FALSE(AnimOp.bHasStrafeDirection);
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.AlphaGapResetsWarpStateButKeepsConsistency", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	Desc.ConsistencySource = EUAFLocomotionWarpingConsistencySource::LastFrame;
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 0.5f);

	// State left over from warping before the alpha dropped to zero.
	AnimOp.StrafeAngleRad = 1.0f;
	AnimOp.StrafeTargetAngleRad = 1.0f;
	AnimOp.bHasStrafeTarget = true;
	AnimOp.Curvature = 0.01f;
	AnimOp.ArcOffsetAmount = 0.5f;
	AnimOp.StrideScale = 0.5f;
	AnimOp.ConsistencyWeight = 0.2f;
	AnimOp.bHasWarpState = true;
	AnimOp.GlobalAlpha = 0.0f;

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());
	const FLegPoseFixture::FResult Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));

	CHECK(Result.RootMotion.GetTranslation().Equals(IncomingRootMotion, Tolerance));
	CHECK_FALSE(AnimOp.bWasSkippedLastEvaluation);
	CHECK(AnimOp.StrafeAngleRad == 0.0f);
	CHECK(AnimOp.StrafeTargetAngleRad == 0.0f);
	CHECK_FALSE(AnimOp.bHasStrafeTarget);
	CHECK(AnimOp.Curvature == 0.0f);
	CHECK(AnimOp.ArcOffsetAmount == 0.0f);
	CHECK(AnimOp.StrideScale == 1.0f);
	CHECK_FALSE(AnimOp.bHasWarpState);

	// The consistency weight blends back in from where it was, rather than jumping to full weight.
	CHECK(FMath::IsNearlyEqual(AnimOp.ConsistencyWeight, 0.2f + DeltaTime / Desc.ConsistencyBlendInTime, 1.e-4f));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.PelvisSolverSettingsApplyLive", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 2.0f);

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());

	// A long stride puts the foot out of reach, so the pelvis pulls down.
	static_cast<void>(Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion)));
	const FVector SpringPosition = AnimOp.PelvisIKFootSolver.PelvisAdjustmentInterp.GetPosition();
	REQUIRE_FALSE(SpringPosition.IsNearlyZero(UE_KINDA_SMALL_NUMBER));

	// An edit to the desc reaches the next solve, and the spring carries on from where it was.
	Desc.PelvisIKFootSolver.PelvisAdjustmentMaxDistance = 0.0;
	const FLegPoseFixture::FResult Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));
	CHECK(AnimOp.PelvisIKFootSolver.PelvisAdjustmentMaxDistance == 0.0);
	CHECK(Result.PelvisLocation.Equals(PelvisLocation, Tolerance));

	// A spring that restarted would match one that solved this update alone.
	FUAFLocomotionWarpingAnimOp RestartedAnimOp;
	Configure(RestartedAnimOp, Desc, IncomingRootMotionSpeed * 2.0f);
	static_cast<void>(Fixture.Evaluate(RestartedAnimOp, FTransform(IncomingRootMotion)));
	const FVector CarriedPosition = AnimOp.PelvisIKFootSolver.PelvisAdjustmentInterp.GetPosition();
	CHECK_FALSE(CarriedPosition.Equals(RestartedAnimOp.PelvisIKFootSolver.PelvisAdjustmentInterp.GetPosition(), UE_KINDA_SMALL_NUMBER));
	CHECK_FALSE(CarriedPosition.Equals(SpringPosition, UE_KINDA_SMALL_NUMBER));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.StrideKeepsTheMotionAlongTheNormal", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 0.5f);

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());

	// A clip climbing as it runs, such as up stairs.
	const FVector Climb(0.0, 0.0, 5.0);
	const FLegPoseFixture::FResult Result = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion + Climb));

	CHECK(FMath::IsNearlyEqual(AnimOp.StrideScale, 0.5f, 1.e-3f));
	CHECK(Result.RootMotion.GetTranslation().Equals(IncomingRootMotion * 0.5 + Climb, Tolerance));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.LastFrameCountsTheFirstUpdatesTurn", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	Desc.ConsistencySource = EUAFLocomotionWarpingConsistencySource::LastFrame;
	Desc.RootYawRateFullWeight = 30.0f;
	Desc.RootYawRateZeroWeight = 60.0f;
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed);

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());

	// The clip turns the root 10 degrees in the first update, 300 degrees per second, with no earlier update to compare with.
	const FTransform TurningRootMotion(FQuat(FVector::UpVector, FMath::DegreesToRadians(10.0f)), IncomingRootMotion);
	static_cast<void>(Fixture.Evaluate(AnimOp, TurningRootMotion));

	CHECK(FMath::IsNearlyEqual(AnimOp.LastFrameRates.RootYawDegreesPerSecond, 300.0f, 1.e-1f));
	CHECK(AnimOp.LastFrameRates.DirectionChangeDegreesPerSecond == 0.0f);
	CHECK(AnimOp.ConsistencyTargetWeight == 0.0f);
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.ArcStraightensWhenTheCharacterSlowsUnderMinSpeed", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed);
	AnimOp.ArcInterpSpeed = 0.0f;
	AnimOp.TargetCurvature = 0.01f;

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());

	static_cast<void>(Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion)));
	CHECK(FMath::IsNearlyEqual(AnimOp.Curvature, 0.01f, 1.e-6f));

	// The clip still moves, but the character has slowed under Min Speed while its curvature window still holds the turn.
	AnimOp.TrajectorySpeed = AnimOp.MinSpeed * 0.5f;
	static_cast<void>(Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion)));
	CHECK(AnimOp.Curvature == 0.0f);
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.PausedUpdateReusesTheWarp", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	FMemMark MemMark(FMemStack::Get());

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed * 0.5f);

	FLegPoseFixture Fixture;
	REQUIRE(Fixture.Setup());
	const FLegPoseFixture::FResult Warped = Fixture.Evaluate(AnimOp, FTransform(IncomingRootMotion));

	// A paused update carries no root motion, and leaves it alone.
	AnimOp.DeltaTime = 0.0f;
	const FLegPoseFixture::FResult Paused = Fixture.Evaluate(AnimOp, FTransform::Identity);
	CHECK(Paused.IKFootLocation.Equals(Warped.IKFootLocation, Tolerance));
	CHECK(Paused.RootMotion.GetTranslation().IsNearlyZero(Tolerance));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.StrafeFollowsTheCharactersOwnTurn", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed);
	AnimOp.StrafeDirectionWorld = TravelDirection(60.0f);
	AnimOp.bHasStrafeDirection = true;

	// Settled at a 60 degree strafe.
	AnimOp.StrafeAngleRad = FMath::DegreesToRadians(60.0f);
	AnimOp.StrafeTargetAngleRad = AnimOp.StrafeAngleRad;
	AnimOp.bHasStrafeTarget = true;
	AnimOp.bWasStrafeTargetMeasured = true;
	AnimOp.StrafeRootMotionDirection = FVector::ForwardVector;

	// The root spins 45 degrees in one update, far faster than Max Direction Follow Rate, while the travel direction holds.
	AnimOp.RootBoneTransform = FTransform(FQuat(FVector::UpVector, FMath::DegreesToRadians(45.0f)));
	AnimOp.UpdateStrafeAngle(FTransform(IncomingRootMotion), FQuat::Identity, true);

	CHECK(FMath::IsNearlyEqual(FMath::RadiansToDegrees(AnimOp.StrafeAngleRad), 15.0f, 1.e-2f));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.StrafeHoldsWhenRootAndTravelTurnTogether", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed);

	AnimOp.StrafeAngleRad = FMath::DegreesToRadians(60.0f);
	AnimOp.StrafeTargetAngleRad = AnimOp.StrafeAngleRad;
	AnimOp.bHasStrafeTarget = true;
	AnimOp.bWasStrafeTargetMeasured = true;
	AnimOp.StrafeRootMotionDirection = FVector::ForwardVector;

	// A teleport turns the root and the travel direction by the same 90 degrees, so the strafe angle should not move.
	AnimOp.RootBoneTransform = FTransform(FQuat(FVector::UpVector, FMath::DegreesToRadians(90.0f)));
	AnimOp.StrafeDirectionWorld = TravelDirection(150.0f);
	AnimOp.bHasStrafeDirection = true;
	AnimOp.UpdateStrafeAngle(FTransform(IncomingRootMotion), FQuat::Identity, true);

	CHECK(FMath::IsNearlyEqual(FMath::RadiansToDegrees(AnimOp.StrafeAngleRad), 60.0f, 1.e-2f));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.StrafeMeasuresTravelInTheRootsSpace", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed);

	AnimOp.StrafeAngleRad = 0.0f;
	AnimOp.StrafeTargetAngleRad = 0.0f;
	AnimOp.bHasStrafeTarget = true;
	AnimOp.bWasStrafeTargetMeasured = true;
	AnimOp.StrafeRootMotionDirection = FVector::ForwardVector;

	// The pose root is yawed 90 degrees in component space, so root motion along the root's X travels along component Y.
	// Travel along Y is then straight ahead for the clip, and needs no strafe.
	AnimOp.StrafeDirectionWorld = TravelDirection(90.0f);
	AnimOp.bHasStrafeDirection = true;
	AnimOp.UpdateStrafeAngle(FTransform(IncomingRootMotion), FQuat(FVector::UpVector, FMath::DegreesToRadians(90.0f)), true);

	CHECK(FMath::IsNearlyEqual(FMath::RadiansToDegrees(AnimOp.StrafeTargetAngleRad), 0.0f, 1.e-2f));
	CHECK(FMath::IsNearlyEqual(FMath::RadiansToDegrees(AnimOp.StrafeAngleRad), 0.0f, 1.e-2f));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.StrafeEasesAFastTravelChange", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed);

	AnimOp.StrafeAngleRad = 0.0f;
	AnimOp.StrafeTargetAngleRad = 0.0f;
	AnimOp.bHasStrafeTarget = true;
	AnimOp.bWasStrafeTargetMeasured = true;
	AnimOp.StrafeRootMotionDirection = FVector::ForwardVector;

	// A wall hit snaps the travel direction 60 degrees in one update.
	AnimOp.StrafeDirectionWorld = TravelDirection(60.0f);
	AnimOp.bHasStrafeDirection = true;
	AnimOp.UpdateStrafeAngle(FTransform(IncomingRootMotion), FQuat::Identity, true);

	// The change eases in, closing Strafe Interp Speed times the delta time of it, a third here.
	const float AngleDegrees = FMath::RadiansToDegrees(AnimOp.StrafeAngleRad);
	CHECK(FMath::IsNearlyEqual(AngleDegrees, 60.0f * DeltaTime * AnimOp.StrafeInterpSpeed, 1.e-2f));
	CHECK(FMath::IsNearlyEqual(FMath::RadiansToDegrees(AnimOp.StrafeTargetAngleRad), 60.0f, 1.e-2f));
}

TEST_CASE("FUAFLocomotionWarpingAnimOp.StrafeFlipsAClipFacingAway", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF;
	using namespace UE::UAF::LocomotionWarpingAnimOpTests;

	const FUAFLocomotionWarpingNodeDesc Desc = MakeDesc();
	FUAFLocomotionWarpingAnimOp AnimOp;
	Configure(AnimOp, Desc, IncomingRootMotionSpeed);
	AnimOp.StrafeInterpSpeed = 0.0f;

	// A forward clip while moving backward is warped by 0 degrees, not 180.
	AnimOp.StrafeDirectionWorld = TravelDirection(180.0f);
	AnimOp.bHasStrafeDirection = true;
	AnimOp.UpdateStrafeAngle(FTransform(IncomingRootMotion), FQuat::Identity, true);

	CHECK(FMath::IsNearlyZero(AnimOp.StrafeAngleRad, 1.e-3f));
	CHECK(AnimOp.StrafeRootMotionDirection.Equals(-FVector::ForwardVector, Tolerance));
}
