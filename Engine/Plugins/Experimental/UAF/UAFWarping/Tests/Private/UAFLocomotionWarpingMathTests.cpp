// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHarness.h"

#include "Animation/TrajectoryTypes.h"
#include "AnimNode/UAFLocomotionWarpingNode.h"
#include "AnimOps/LocomotionWarpingMath.h"
#include "BoneControllers/BoneControllerSolvers.h"
#include "UAFWarpingClipTestFixtures.h"

#include <catch2/catch_test_macros.hpp>
#include <limits>

namespace UE::UAF::LocomotionWarpingMathTests
{
using WarpingClipTests::FTestClip;

// A trajectory along a circle of the given radius, turning right, passing the origin heading along X at time 0.
[[nodiscard]] static FTransformTrajectory MakeCircleTrajectory(float Radius, float Speed, float FirstTime, float LastTime)
{
	FTransformTrajectory Trajectory;
	const int32 FirstStep = FMath::RoundToInt(FirstTime * 20.0f);
	const int32 LastStep = FMath::RoundToInt(LastTime * 20.0f);
	for (int32 Step = FirstStep; Step <= LastStep; ++Step)
	{
		const float Time = static_cast<float>(Step) / 20.0f;
		const float AngleRad = Speed * Time / Radius;
		FTransformTrajectorySample& Sample = Trajectory.Samples.AddDefaulted_GetRef();
		Sample.TimeInSeconds = Time;
		Sample.Position = FVector(Radius * FMath::Sin(AngleRad), Radius - Radius * FMath::Cos(AngleRad), 0.0f);
	}
	return Trajectory;
}

// A trajectory that runs along X, then comes straight back at time 0.
[[nodiscard]] static FTransformTrajectory MakeReversalTrajectory(float Speed)
{
	FTransformTrajectory Trajectory;
	for (int32 Step = -10; Step <= 10; ++Step)
	{
		const float Time = static_cast<float>(Step) / 20.0f;
		FTransformTrajectorySample& Sample = Trajectory.Samples.AddDefaulted_GetRef();
		Sample.TimeInSeconds = Time;
		Sample.Position = FVector(-Speed * FMath::Abs(Time), 0.0f, 0.0f);
	}
	return Trajectory;
}
}

TEST_CASE("LocomotionWarpingMath.SoftLimitReachNeverShortensTheAnimatedLength", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;

	// Inside the soft zone the reach passes through.
	CHECK(SoftLimitReach(80.0f, 80.0f, 100.0f, 5.0f) == 80.0f);

	// An animated leg already past the limit keeps its length.
	CHECK(SoftLimitReach(102.0f, 102.0f, 100.0f, 5.0f) >= 102.0f);
	CHECK(SoftLimitReach(110.0f, 102.0f, 100.0f, 5.0f) >= 102.0f);

	// The ease approaches the limit without reaching it.
	// Far past it the gap is below float precision, so this measures where it is still visible.
	const float Eased = SoftLimitReach(110.0f, 80.0f, 100.0f, 5.0f);
	CHECK(Eased > 99.0f);
	CHECK(Eased < 100.0f);
	CHECK(SoftLimitReach(1000.0f, 80.0f, 100.0f, 5.0f) <= 100.0f);

	// The ease leaves the soft start with a slope of 1, so a small step past it is followed almost exactly.
	CHECK(FMath::IsNearlyEqual(SoftLimitReach(95.01f, 80.0f, 100.0f, 5.0f), 95.01f, 1.e-3f));

	// A soft distance of 0 is a hard limit.
	CHECK(SoftLimitReach(120.0f, 80.0f, 100.0f, 0.0f) == 100.0f);
}

TEST_CASE("LocomotionWarpingMath.RateWeightHonorsItsThresholds", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;

	CHECK(GetRateWeight(1000.0f, 180.0f, 0.0f) == 1.0f);
	CHECK(GetRateWeight(100.0f, 180.0f, 540.0f) == 1.0f);
	CHECK(GetRateWeight(600.0f, 180.0f, 540.0f) == 0.0f);

	const float Between = GetRateWeight(360.0f, 180.0f, 540.0f);
	CHECK(Between > 0.0f);
	CHECK(Between < 1.0f);

	// Equal thresholds step at the zero weight rate.
	CHECK(GetRateWeight(299.0f, 300.0f, 300.0f) == 1.0f);
	CHECK(GetRateWeight(300.0f, 300.0f, 300.0f) == 0.0f);
}

TEST_CASE("LocomotionWarpingMath.RootMotionRatesMeasureDirectionSpeedAndYaw", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;

	// A quarter turn of travel over a tenth of a second.
	const FRootMotionRates Turn = MeasureRootMotionRates(FVector(100.0, 0.0, 0.0), FVector(0.0, 100.0, 0.0), 0.0f, 0.1f, 10.0f, FVector::UpVector);
	CHECK(FMath::IsNearlyEqual(Turn.DirectionChangeDegreesPerSecond, 900.0f, 0.1f));
	CHECK(Turn.SpeedChangeFractionPerSecond == 0.0f);

	// Halving the speed over a tenth of a second.
	const FRootMotionRates Slow = MeasureRootMotionRates(FVector(100.0, 0.0, 0.0), FVector(50.0, 0.0, 0.0), 0.0f, 0.1f, 10.0f, FVector::UpVector);
	CHECK(FMath::IsNearlyEqual(Slow.SpeedChangeFractionPerSecond, 5.0f, 1.e-3f));

	// Under Min Speed a velocity has no direction to compare.
	const FRootMotionRates Idle = MeasureRootMotionRates(FVector(5.0, 0.0, 0.0), FVector(0.0, 100.0, 0.0), 0.0f, 0.1f, 10.0f, FVector::UpVector);
	CHECK(Idle.DirectionChangeDegreesPerSecond == 0.0f);

	const FRootMotionRates Spin = MeasureRootMotionRates(FVector::ZeroVector, FVector::ZeroVector, FMath::DegreesToRadians(9.0f), 0.1f, 10.0f, FVector::UpVector);
	CHECK(FMath::IsNearlyEqual(Spin.RootYawDegreesPerSecond, 90.0f, 1.e-2f));
}

TEST_CASE("LocomotionWarpingMath.RootMotionRatesMeasureAcrossTheWarpPlane", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;

	// With the warp plane standing on X, a quarter turn from Y to Z is a change of direction.
	const FRootMotionRates Turn = MeasureRootMotionRates(FVector(0.0, 100.0, 0.0), FVector(0.0, 0.0, 100.0), 0.0f, 0.1f, 10.0f, FVector::ForwardVector);
	CHECK(FMath::IsNearlyEqual(Turn.DirectionChangeDegreesPerSecond, 900.0f, 0.1f));

	// Motion along the normal is not in the plane, so speeding up along it changes nothing.
	const FRootMotionRates AlongNormal = MeasureRootMotionRates(FVector(100.0, 50.0, 0.0), FVector(500.0, 50.0, 0.0), 0.0f, 0.1f, 10.0f, FVector::ForwardVector);
	CHECK(AlongNormal.SpeedChangeFractionPerSecond == 0.0f);
	CHECK(AlongNormal.DirectionChangeDegreesPerSecond == 0.0f);
}

TEST_CASE("LocomotionWarpingMath.ConsistencyWeightTakesTheLowestMeasure", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;

	FUAFLocomotionWarpingNodeDesc Desc;
	Desc.RootYawRateFullWeight = 90.0f;
	Desc.RootYawRateZeroWeight = 180.0f;

	FRootMotionRates Rates;
	CHECK(ComputeConsistencyWeight(Desc, Rates) == 1.0f);

	Rates.RootYawDegreesPerSecond = 200.0f;
	CHECK(ComputeConsistencyWeight(Desc, Rates) == 0.0f);

	Rates.RootYawDegreesPerSecond = 0.0f;
	Rates.DirectionChangeDegreesPerSecond = 1000.0f;
	CHECK(ComputeConsistencyWeight(Desc, Rates) == 0.0f);
}

TEST_CASE("LocomotionWarpingMath.CurvatureIsExactOnACircle", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;
	using namespace UE::UAF::LocomotionWarpingMathTests;

	const FTransformTrajectory Trajectory = MakeCircleTrajectory(200.0f, 300.0f, -1.0f, 1.0f);
	const float Curvature = ComputeCurvature(Trajectory, 0.2f, FVector::UpVector, 10.0f);
	CHECK(FMath::IsNearlyEqual(Curvature, 1.0f / 200.0f, 1.e-5f));

	const FTransformTrajectory LeftTurn = MakeCircleTrajectory(-200.0f, 300.0f, -1.0f, 1.0f);
	CHECK(FMath::IsNearlyEqual(ComputeCurvature(LeftTurn, 0.2f, FVector::UpVector, 10.0f), -1.0f / 200.0f, 1.e-5f));
}

TEST_CASE("LocomotionWarpingMath.CurvatureLooksAheadWithoutHistory", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;
	using namespace UE::UAF::LocomotionWarpingMathTests;

	const FTransformTrajectory Trajectory = MakeCircleTrajectory(200.0f, 300.0f, 0.0f, 1.0f);
	CHECK(FMath::IsNearlyEqual(ComputeCurvature(Trajectory, 0.2f, FVector::UpVector, 10.0f), 1.0f / 200.0f, 1.e-5f));
}

TEST_CASE("LocomotionWarpingMath.CurvatureUsesHistoryWithoutFuture", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;
	using namespace UE::UAF::LocomotionWarpingMathTests;

	const FTransformTrajectory Trajectory = MakeCircleTrajectory(200.0f, 300.0f, -1.0f, 0.0f);
	CHECK(FMath::IsNearlyEqual(ComputeCurvature(Trajectory, 0.2f, FVector::UpVector, 10.0f), 1.0f / 200.0f, 1.e-5f));
}

TEST_CASE("LocomotionWarpingMath.CurvatureIsZeroForAReversalAndInPlace", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;
	using namespace UE::UAF::LocomotionWarpingMathTests;

	CHECK(ComputeCurvature(MakeReversalTrajectory(300.0f), 0.2f, FVector::UpVector, 10.0f) == 0.0f);

	// Slower than Min Speed is turning in place, which has no usable radius.
	const FTransformTrajectory Slow = MakeCircleTrajectory(20.0f, 5.0f, -1.0f, 1.0f);
	CHECK(ComputeCurvature(Slow, 0.2f, FVector::UpVector, 10.0f) == 0.0f);
}

TEST_CASE("LocomotionWarpingMath.MinTurnRadiusClampsTightTurns", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;

	CHECK(ApplyMinTurnRadius(1.0f / 50.0f, 100.0f) == 1.0f / 100.0f);
	CHECK(ApplyMinTurnRadius(-1.0f / 50.0f, 100.0f) == -1.0f / 100.0f);
	CHECK(ApplyMinTurnRadius(1.0f / 500.0f, 100.0f) == 1.0f / 500.0f);
	CHECK(ApplyMinTurnRadius(std::numeric_limits<float>::quiet_NaN(), 100.0f) == 0.0f);
}

TEST_CASE("LocomotionWarpingMath.PlanarVelocityIgnoresHeight", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;

	FTransformTrajectory Trajectory;
	for (int32 Step = -2; Step <= 2; ++Step)
	{
		FTransformTrajectorySample& Sample = Trajectory.Samples.AddDefaulted_GetRef();
		Sample.TimeInSeconds = static_cast<float>(Step) * 0.1f;
		Sample.Position = FVector(300.0f, 0.0f, 50.0f) * Sample.TimeInSeconds;
	}

	CHECK(GetPlanarVelocityAtTime(Trajectory, 0.0f, FVector::UpVector).Equals(FVector(300.0, 0.0, 0.0), 1.e-2));

	// A time past the last sample measures the last window rather than none.
	CHECK(GetPlanarVelocityAtTime(Trajectory, 1.0f, FVector::UpVector).Equals(FVector(300.0, 0.0, 0.0), 1.e-2));

	// A single sample has no window to measure across.
	FTransformTrajectory Single;
	Single.Samples.AddDefaulted();
	CHECK(GetPlanarVelocityAtTime(Single, 0.0f, FVector::UpVector).IsZero());
}

TEST_CASE("LocomotionWarpingMath.PelvisSolveMovesOnlyAlongTheAxis", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;

	// Two feet 20 cm either side of a pelvis 100 cm up, both stepped 30 cm forward.
	const FVector PelvisLocation(0.0, 0.0, 100.0);
	const float FootDistance = static_cast<float>(FVector(20.0, 0.0, 100.0).Size());
	const float FootDistances[] = { FootDistance, FootDistance };
	const FVector FootLocations[] = { FVector(30.0, -20.0, 0.0), FVector(30.0, 20.0, 0.0) };

	FIKFootPelvisPullDownSolver Solver;
	Solver.PelvisAdjustmentInterpAlpha = 1.0;
	Solver.PelvisAdjustmentMaxDistance = 100.0;
	Solver.PelvisAdjustmentMaxIter = 20;
	Solver.PelvisAdjustmentErrorTolerance = 1.e-4;

	// Run the spring until it settles.
	FVector Solved = PelvisLocation;
	for (int32 Step = 0; Step < 300; ++Step)
	{
		Solved = SolvePelvisAlongAxis(Solver, PelvisLocation, FVector::UpVector, FootDistances, FootLocations, 1.0f / 30.0f);
	}

	// The pelvis drops straight down until each foot is back at its distance, rather than leaning forward toward them.
	CHECK(FMath::IsNearlyZero(Solved.X, 1.e-3));
	CHECK(FMath::IsNearlyZero(Solved.Y, 1.e-3));
	CHECK(FMath::IsNearlyEqual(FVector::Dist(Solved, FootLocations[0]), FootDistance, 1.e-2f));
	CHECK(Solved.Z < PelvisLocation.Z);

	// A tilted axis keeps the move on that axis.
	const FVector TiltedAxis = FQuat(FVector::ForwardVector, FMath::DegreesToRadians(20.0f)).RotateVector(FVector::UpVector);
	FIKFootPelvisPullDownSolver TiltedSolver = Solver;
	TiltedSolver.PelvisAdjustmentInterp.Reset();
	for (int32 Step = 0; Step < 300; ++Step)
	{
		Solved = SolvePelvisAlongAxis(TiltedSolver, PelvisLocation, TiltedAxis, FootDistances, FootLocations, 1.0f / 30.0f);
	}
	CHECK(((Solved - PelvisLocation) ^ TiltedAxis).IsNearlyZero(1.e-3));
	CHECK(((Solved - PelvisLocation) | TiltedAxis) < 0.0);

	// The move is limited to Pelvis Adjustment Max Distance.
	FIKFootPelvisPullDownSolver LimitedSolver = Solver;
	LimitedSolver.PelvisAdjustmentInterp.Reset();
	LimitedSolver.PelvisAdjustmentMaxDistance = 2.0;
	for (int32 Step = 0; Step < 300; ++Step)
	{
		Solved = SolvePelvisAlongAxis(LimitedSolver, PelvisLocation, FVector::UpVector, FootDistances, FootLocations, 1.0f / 30.0f);
	}
	CHECK(FMath::IsNearlyEqual(Solved.Z, 98.0, 1.e-3));
}

TEST_CASE("LocomotionWarpingMath.PredictedRatesSeeAChangeInTheWindow", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;
	using namespace UE::UAF::LocomotionWarpingMathTests;

	FTestClip Clip;
	UE::UAF::WarpingClipTests::MakeQuarterTurnClip(Clip);

	FRootMotionRates Rates;
	REQUIRE(MeasurePredictedRootMotionRates(Clip, Clip, FPredictionWindow{ 0.1f, 0.3f, 5 }, 10.0f, FVector::UpVector, Rates));
	CHECK(Clip.RequestedStartTimes.Num() == 4);

	// The 0.1 second segment across the turn heads halfway between X and Y, so the turn shows as two 45 degree changes.
	CHECK(FMath::IsNearlyEqual(Rates.DirectionChangeDegreesPerSecond, 450.0f, 1.0f));
}

TEST_CASE("LocomotionWarpingMath.PredictedRatesOfASteadyClipAreZero", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;
	using namespace UE::UAF::LocomotionWarpingMathTests;

	FTestClip Clip;
	Clip.CurrentTime = 0.5f;
	Clip.Extract = [](float StartTime, float DeltaTime) { return FTransform(FVector(300.0, 0.0, 0.0) * DeltaTime); };

	FRootMotionRates Rates;
	REQUIRE(MeasurePredictedRootMotionRates(Clip, Clip, FPredictionWindow{ 0.1f, 0.3f, 5 }, 10.0f, FVector::UpVector, Rates));
	CHECK(Rates.DirectionChangeDegreesPerSecond < 1.0f);
	CHECK(Rates.SpeedChangeFractionPerSecond == 0.0f);
	CHECK(Rates.RootYawDegreesPerSecond == 0.0f);
}

TEST_CASE("LocomotionWarpingMath.PredictedWindowWrapsOnALoopingClip", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;
	using namespace UE::UAF::LocomotionWarpingMathTests;

	FTestClip Clip;
	Clip.CurrentTime = 0.05f;
	Clip.bIsLooping = true;

	FRootMotionRates Rates;
	REQUIRE(MeasurePredictedRootMotionRates(Clip, Clip, FPredictionWindow{ 0.1f, 0.3f, 5 }, 10.0f, FVector::UpVector, Rates));
	REQUIRE(Clip.RequestedStartTimes.Num() == 4);
	CHECK(FMath::IsNearlyEqual(Clip.RequestedStartTimes[0], 0.95f, 1.e-4f));
	for (const float StartTime : Clip.RequestedStartTimes)
	{
		CHECK(StartTime >= 0.0f);
		CHECK(StartTime < Clip.Duration);
	}
}

TEST_CASE("LocomotionWarpingMath.PredictedWindowSlidesInsideANonLoopingClip", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;
	using namespace UE::UAF::LocomotionWarpingMathTests;

	FTestClip Clip;
	Clip.CurrentTime = 0.95f;
	Clip.bIsLooping = false;

	FRootMotionRates Rates;
	REQUIRE(MeasurePredictedRootMotionRates(Clip, Clip, FPredictionWindow{ 0.1f, 0.3f, 5 }, 10.0f, FVector::UpVector, Rates));
	REQUIRE(Clip.RequestedStartTimes.Num() == 4);

	// The window keeps its full length, ending at the clip's end.
	CHECK(FMath::IsNearlyEqual(Clip.RequestedStartTimes[0], 0.6f, 1.e-4f));
	CHECK(FMath::IsNearlyEqual(Clip.RequestedDeltaTimes[0], 0.1f, 1.e-4f));
}

TEST_CASE("LocomotionWarpingMath.PredictedRatesNeedAClipWithLength", "[UAF][UAFWarping][unit][MustPass]")
{
	using namespace UE::UAF::LocomotionWarping;
	using namespace UE::UAF::LocomotionWarpingMathTests;

	FTestClip Clip;
	Clip.Duration = 0.0f;

	FRootMotionRates Rates;
	CHECK_FALSE(MeasurePredictedRootMotionRates(Clip, Clip, FPredictionWindow{ 0.1f, 0.3f, 5 }, 10.0f, FVector::UpVector, Rates));

	Clip.Duration = 1.0f;
	CHECK_FALSE(MeasurePredictedRootMotionRates(Clip, Clip, FPredictionWindow{ 0.0f, 0.0f, 5 }, 10.0f, FVector::UpVector, Rates));
}
