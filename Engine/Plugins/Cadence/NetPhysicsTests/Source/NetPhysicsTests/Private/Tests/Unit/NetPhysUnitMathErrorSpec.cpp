// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/ChaosMarshallingManager.h"
#include "Chaos/Framework/ChaosResultsManager.h"
#include "Chaos/Framework/PhysicsProxyBase.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/PullPhysicsDataImp.h"
#include "Components/StaticMeshComponent.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "Math/Quat.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSettings.h"
#include "NetPhysTestSpec.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "Templates/UniquePtr.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitMathError
{
	static const TCHAR* const ExponentialDecayName = TEXT("p.RenderInterp.ApplyExponentialDecay");
	static const TCHAR* const LinearHalfLifeName = TEXT("p.RenderInterp.ExponentialDecayLinearHalfLife");
	static const TCHAR* const AngularHalfLifeName = TEXT("p.RenderInterp.ExponentialDecayAngularHalfLife");
	static const TCHAR* const LinearThresholdName = TEXT("p.RenderInterp.MinimumLinearThreshold");
	static const TCHAR* const AngularThresholdName = TEXT("p.RenderInterp.MinimumAngularThreshold");
	static const TCHAR* const DurationName = TEXT("p.RenderInterp.ErrorCorrectionDuration");
	static const TCHAR* const MaximumDistanceName = TEXT("p.RenderInterp.MaximumErrorCorrectionBeforeSnapping");
	static const TCHAR* const DesyncTimeName = TEXT("p.RenderInterp.MaximumErrorCorrectionDesyncTimeBeforeSnapping");
	static const TCHAR* const DirectionalMultiplierName = TEXT("p.RenderInterp.DirectionalDecayMultiplier");
	static const TCHAR* const VelocityCorrectionName = TEXT("p.RenderInterp.ErrorVelocityCorrection");
	static const TCHAR* const VelocityDurationName = TEXT("p.RenderInterp.ErrorVelocitySmoothingDuration");
	static const TCHAR* const SnapToLatestName = TEXT("p.RenderInterp.SnapToLatest");

	/** Centimetres and radians a measured offset may differ from its formula. */
	static constexpr double PositionTolerance = 1.e-3;
	static constexpr double AngleTolerance = 1.e-4;

	static FString ToText(const FVector& Value)
	{
		return FString::Printf(TEXT("(%.4f, %.4f, %.4f)"), Value.X, Value.Y, Value.Z);
	}

	/** The share of a linear error left TicksSinceError ticks after the tick it comes from, over a window of DurationTicks. */
	static double LinearShare(int32 TicksSinceError, int32 DurationTicks)
	{
		return FMath::Clamp(static_cast<double>(DurationTicks - TicksSinceError) / static_cast<double>(DurationTicks), 0.0, 1.0);
	}

	/** The share of an exponential error left after Seconds with the half-life HalfLife. */
	static double ExponentialShare(double Seconds, double HalfLife)
	{
		return FMath::Pow(0.5, Seconds / HalfLife);
	}

	/** Updates Data one tick at a time after LastUpdatedTick and returns the first tick it no longer smooths at; INDEX_NONE after MaxTicks. */
	static int32 FindFirstTickNotSmoothing(FProxyInterpolationBase& Data, int32 LastUpdatedTick, double Dt, int32 MaxTicks)
	{
		for (int32 Tick = LastUpdatedTick + 1; Tick <= LastUpdatedTick + MaxTicks; ++Tick)
		{
			Data.UpdateError(Tick, Dt);
			if (!Data.IsErrorSmoothing())
			{
				return Tick;
			}
		}
		return INDEX_NONE;
	}

	/** A linear error object that got one error at Tick and the update of that same tick, as a pull does. */
	static void AccumulateAndUpdate(FProxyInterpolationError& Data, const FVector& ErrorX, int32 Tick, int32 DurationTicks, double Dt)
	{
		Data.AccumulateErrorXR(Chaos::FVec3(ErrorX), FQuat::Identity, Tick, DurationTicks);
		Data.UpdateError(Tick, Dt);
	}

	/** What one hand-made pull hands to the proxy besides the body's own pose. */
	struct FHandMadePull
	{
		FVector ErrorX = FVector::ZeroVector;
		FQuat ErrorR = FQuat::Identity;
		bool bResetError = false;
		FVector PreviousVelocity = FVector::ZeroVector;
		FVector NextVelocity = FVector::ZeroVector;
		/** The step from the previous result to the next. */
		FVector Movement = FVector::ZeroVector;
	};

	struct FPullOutcome
	{
		EProxyInterpolationType Type = EProxyInterpolationType::Base;
		bool bSmoothing = false;
		/** The offset at the previous result and at the next. */
		FVector OffsetPrevious = FVector::ZeroVector;
		FVector Offset = FVector::ZeroVector;
		FVector PhysicsX = FVector::ZeroVector;
		FVector RenderedX = FVector::ZeroVector;
	};

	/** Calls the proxy's pull with two results made from the body's game thread pose and an error, at alpha 1 and the solver's timestamp, and reads what it left. */
	static FPullOutcome PullOnce(Chaos::FSingleParticlePhysicsProxy& Proxy, const FHandMadePull& Pull, double Dt, int32 SyncTimestamp)
	{
		Chaos::FRigidBodyHandle_External& Body = Proxy.GetGameThreadAPI();

		Chaos::FDirtyRigidParticleData Previous;
		Previous.SetProxy(Proxy);
		Previous.X = Body.X();
		Previous.R = Body.R();
		Previous.V = Chaos::FVec3(Pull.PreviousVelocity);
		Previous.W = Chaos::FVec3(FVector::ZeroVector);
		Previous.ObjectState = Body.ObjectState();

		Chaos::FDirtyRigidParticleData Next;
		Next.SetProxy(Proxy);
		Next.X = Previous.X + Chaos::FVec3(Pull.Movement);
		Next.R = Previous.R;
		Next.V = Chaos::FVec3(Pull.NextVelocity);
		Next.W = Chaos::FVec3(FVector::ZeroVector);
		Next.ObjectState = Previous.ObjectState;

		Chaos::FDirtyRigidParticleReplicationErrorData Error;
		Error.ErrorX = Chaos::FVec3(Pull.ErrorX);
		Error.ErrorR = Pull.ErrorR;
		Error.bResetError = Pull.bResetError;

		const Chaos::FRealSingle Alpha = 1.0f;
		Proxy.PullFromPhysicsState(Previous, SyncTimestamp, &Next, &Alpha, &Error, Dt);

		FPullOutcome Outcome;
		Outcome.PhysicsX = Next.X;
		Outcome.RenderedX = Body.X();
		if (const FProxyInterpolationBase* Data = Proxy.GetInterpolationData())
		{
			Outcome.Type = Data->GetInterpolationType();
			Outcome.bSmoothing = Data->IsErrorSmoothing();
			Outcome.OffsetPrevious = Data->GetErrorX(0.0f);
			Outcome.Offset = Data->GetErrorX(1.0f);
		}
		return Outcome;
	}

	static bool IsAccepted(const FPullOutcome& Outcome, const FVector& ErrorX)
	{
		return Outcome.bSmoothing && Outcome.OffsetPrevious.Equals(ErrorX, PositionTolerance) && Outcome.RenderedX.Equals(Outcome.PhysicsX + Outcome.Offset, PositionTolerance);
	}

	static bool IsDropped(const FPullOutcome& Outcome)
	{
		return !Outcome.bSmoothing && Outcome.OffsetPrevious.IsNearlyZero(PositionTolerance) && Outcome.Offset.IsNearlyZero(PositionTolerance) && Outcome.RenderedX.Equals(Outcome.PhysicsX, PositionTolerance);
	}

	static Chaos::FDirtyRigidParticleReplicationErrorData MakeError(const FVector& ErrorX)
	{
		Chaos::FDirtyRigidParticleReplicationErrorData Error;
		Error.ErrorX = Chaos::FVec3(ErrorX);
		Error.ErrorR = FQuat::Identity;
		return Error;
	}

	/** A proxy outside any solver: the results manager only uses it as the key of an error. */
	static TUniquePtr<Chaos::FSingleParticlePhysicsProxy> MakeKeyProxy()
	{
		return TUniquePtr<Chaos::FSingleParticlePhysicsProxy>(Chaos::FSingleParticlePhysicsProxy::Create(Chaos::FPBDRigidParticle::CreateParticle(), nullptr));
	}

	static FString ErrorText(const Chaos::FPullPhysicsData& PullData, const IPhysicsProxyBase* Key)
	{
		const Chaos::FDirtyRigidParticleReplicationErrorData* Found = PullData.DirtyRigidErrors.Find(Key);
		return Found ? ToText(Found->ErrorX) : FString(TEXT("none"));
	}

	static bool HasError(const Chaos::FPullPhysicsData& PullData, const IPhysicsProxyBase* Key, const FVector& ErrorX)
	{
		const Chaos::FDirtyRigidParticleReplicationErrorData* Found = PullData.DirtyRigidErrors.Find(Key);
		return Found != nullptr && FVector(Found->ErrorX).Equals(ErrorX, PositionTolerance);
	}
}

/** Unit.Math: the render offset a resimulation correction leaves on a body: how it is accepted, accumulated, decayed and carried between results. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathErrorSpec, "Unit.Math", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up without a host and returns the owner's world; null after a failed set-up. */
	UWorld* SetUpClientWorld();
	/** Spawns NumBodies simulated cubes without gravity in World, ticks until they exist and returns their proxies; an entry is null for a body without one. */
	TArray<Chaos::FSingleParticlePhysicsProxy*> SpawnBodies(UWorld& World, int32 NumBodies);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathErrorSpec)

void FNetPhysUnitMathErrorSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathError;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	Case(TEXT("U-MAT-06 Exponential decay follows the half-life"), [this]()
	{
		const float LinearHalfLife = 0.1f;
		const float AngularHalfLife = 0.05f;
		FScopedNetPhysicsSettings CVars;
		const bool bCVarsSet = CVars.SetInt(ExponentialDecayName, 1) && CVars.SetFloat(LinearHalfLifeName, LinearHalfLife) && CVars.SetFloat(AngularHalfLifeName, AngularHalfLife)
			&& CVars.SetFloat(LinearThresholdName, 0.01f) && CVars.SetFloat(AngularThresholdName, 0.0001f);
		if (!Check(TEXT("U-MAT-06.1"), bCVarsSet, TEXT("the exponential decay console variables could not be set")))
		{
			return;
		}

		const int32 Tick = 100;
		const int32 DurationTicks = 9;
		const int32 NumTicks = 6;
		const double Dt = 1.0 / 30.0;
		const FVector ErrorX(120.0, -40.0, 30.0);
		const double ErrorAngle = 0.4;
		const FQuat ErrorR(FVector::UpVector, ErrorAngle);

		/** The error comes from the tick before the one it is accepted at, so the update of that tick is the first tick of decay. */
		FProxyInterpolationError PerTick;
		PerTick.AccumulateErrorXR(Chaos::FVec3(ErrorX), ErrorR, Tick, DurationTicks);
		double MaxDeviation = 0.0;
		double MaxAngleDeviation = 0.0;
		double ShareAfterHalfLife = 0.0;
		for (int32 NumElapsed = 1; NumElapsed <= NumTicks; ++NumElapsed)
		{
			PerTick.UpdateError(Tick - 1 + NumElapsed, Dt);
			const FVector Offset = PerTick.GetErrorX(1.0f);
			MaxDeviation = FMath::Max(MaxDeviation, FVector::Dist(Offset, ErrorX * ExponentialShare(NumElapsed * Dt, LinearHalfLife)));
			MaxAngleDeviation = FMath::Max(MaxAngleDeviation, FMath::Abs(PerTick.GetErrorR(1.0f).GetAngle() - ErrorAngle * ExponentialShare(NumElapsed * Dt, AngularHalfLife)));
			if (NumElapsed == 3)
			{
				ShareAfterHalfLife = Offset.Size() / ErrorX.Size();
			}
		}
		LogValue(TEXT("ExponentialMaxDeviation"), MaxDeviation);
		LogValue(TEXT("ExponentialShareAfterHalfLife"), ShareAfterHalfLife);
		Check(TEXT("U-MAT-06.2"), MaxDeviation <= PositionTolerance,
			FString::Printf(TEXT("over %d ticks the position offset differs from Error * 0.5^(t / %g s) by up to %g cm"), NumTicks, LinearHalfLife, MaxDeviation));
		Check(TEXT("U-MAT-06.3"), MaxAngleDeviation <= AngleTolerance,
			FString::Printf(TEXT("over %d ticks the rotation offset angle differs from Angle * 0.5^(t / %g s) by up to %g rad"), NumTicks, AngularHalfLife, MaxAngleDeviation));
		Check(TEXT("U-MAT-06.4"), FMath::IsNearlyEqual(ShareAfterHalfLife, 0.5, 1.e-4),
			FString::Printf(TEXT("after one half-life of %g s (3 ticks) %g of the offset is left, expected half"), LinearHalfLife, ShareAfterHalfLife));

		const FVector AtPreviousTick = ErrorX * ExponentialShare((NumTicks - 1) * Dt, LinearHalfLife);
		const FVector AtThisTick = ErrorX * ExponentialShare(NumTicks * Dt, LinearHalfLife);
		Check(TEXT("U-MAT-06.5"), FVector(PerTick.GetErrorX(0.0f)).Equals(AtPreviousTick, PositionTolerance) && FVector(PerTick.GetErrorX(0.5f)).Equals((AtPreviousTick + AtThisTick) * 0.5, PositionTolerance),
			FString::Printf(TEXT("between two results the offset reads %s at alpha 0 and %s at alpha 0.5, expected the previous tick's %s and the midpoint to this tick's %s"),
				*ToText(PerTick.GetErrorX(0.0f)), *ToText(PerTick.GetErrorX(0.5f)), *ToText(AtPreviousTick), *ToText(AtThisTick)));

		/** Decay is counted in simulation ticks, however many of them one update covers. */
		FProxyInterpolationError AllAtOnce;
		AllAtOnce.AccumulateErrorXR(Chaos::FVec3(ErrorX), ErrorR, Tick, DurationTicks);
		AllAtOnce.UpdateError(Tick - 1 + NumTicks, Dt);
		const FVector OffsetAllAtOnce = AllAtOnce.GetErrorX(1.0f);
		Check(TEXT("U-MAT-06.6"), OffsetAllAtOnce.Equals(AtThisTick, PositionTolerance) && FMath::IsNearlyEqual(AllAtOnce.GetErrorR(1.0f).GetAngle(), ErrorAngle * ExponentialShare(NumTicks * Dt, AngularHalfLife), AngleTolerance),
			FString::Printf(TEXT("one update over %d ticks leaves %s, expected the same %s as %d updates of one tick"), NumTicks, *ToText(OffsetAllAtOnce), *ToText(AtThisTick), NumTicks));
		const bool bDecayedWithoutTick = AllAtOnce.UpdateError(Tick - 1 + NumTicks, Dt);
		Check(TEXT("U-MAT-06.7"), !bDecayedWithoutTick && FVector(AllAtOnce.GetErrorX(1.0f)).Equals(OffsetAllAtOnce, 0.0),
			FString::Printf(TEXT("a second update at the same simulation tick decayed (%d) and left %s, expected no decay and %s"), bDecayedWithoutTick, *ToText(AllAtOnce.GetErrorX(1.0f)), *ToText(OffsetAllAtOnce)));

		/** A new error is added to what is left of the old one and both go on decaying. */
		const FVector SecondErrorX(0.0, 50.0, 0.0);
		PerTick.AccumulateErrorXR(Chaos::FVec3(SecondErrorX), FQuat::Identity, Tick + NumTicks, DurationTicks);
		const FVector AtSecondError = PerTick.GetErrorX(1.0f);
		PerTick.UpdateError(Tick + NumTicks, Dt);
		const FVector ExpectedAfterSecond = (AtThisTick + SecondErrorX) * ExponentialShare(Dt, LinearHalfLife);
		Check(TEXT("U-MAT-06.8"), AtSecondError.Equals(AtThisTick + SecondErrorX, PositionTolerance) && FVector(PerTick.GetErrorX(1.0f)).Equals(ExpectedAfterSecond, PositionTolerance),
			FString::Printf(TEXT("a second error %s gave the offset %s and one tick later %s, expected %s and %s"), *ToText(SecondErrorX), *ToText(AtSecondError), *ToText(PerTick.GetErrorX(1.0f)), *ToText(AtThisTick + SecondErrorX), *ToText(ExpectedAfterSecond)));

		/** A half-life of zero drops that part of the offset at the first tick. */
		const bool bZeroLinearSet = CVars.SetFloat(LinearHalfLifeName, 0.0f);
		FProxyInterpolationError NoLinearHalfLife;
		NoLinearHalfLife.AccumulateErrorXR(Chaos::FVec3(ErrorX), ErrorR, Tick, DurationTicks);
		NoLinearHalfLife.UpdateError(Tick, Dt);
		const bool bZeroAngularSet = CVars.SetFloat(LinearHalfLifeName, LinearHalfLife) && CVars.SetFloat(AngularHalfLifeName, 0.0f);
		FProxyInterpolationError NoAngularHalfLife;
		NoAngularHalfLife.AccumulateErrorXR(Chaos::FVec3(ErrorX), ErrorR, Tick, DurationTicks);
		NoAngularHalfLife.UpdateError(Tick, Dt);
		Check(TEXT("U-MAT-06.9"), bZeroLinearSet && bZeroAngularSet
			&& FVector(NoLinearHalfLife.GetErrorX(1.0f)).IsNearlyZero(PositionTolerance) && FMath::IsNearlyEqual(NoLinearHalfLife.GetErrorR(1.0f).GetAngle(), ErrorAngle * ExponentialShare(Dt, AngularHalfLife), AngleTolerance)
			&& FVector(NoAngularHalfLife.GetErrorX(1.0f)).Equals(ErrorX * ExponentialShare(Dt, LinearHalfLife), PositionTolerance) && FMath::IsNearlyZero(NoAngularHalfLife.GetErrorR(1.0f).GetAngle(), AngleTolerance),
			FString::Printf(TEXT("linear half-life 0 left the position %s and the angle %g; angular half-life 0 left the position %s and the angle %g; expected the part with half-life 0 gone after one tick and the other decayed by one tick"),
				*ToText(NoLinearHalfLife.GetErrorX(1.0f)), NoLinearHalfLife.GetErrorR(1.0f).GetAngle(), *ToText(NoAngularHalfLife.GetErrorX(1.0f)), NoAngularHalfLife.GetErrorR(1.0f).GetAngle()));

		/** The linear threshold is compared with the squared size: sizes 8, 4, 2, 1 against 3. */
		const float SquaredThreshold = 3.0f;
		const bool bThresholdSet = CVars.SetFloat(LinearHalfLifeName, static_cast<float>(Dt)) && CVars.SetFloat(AngularHalfLifeName, AngularHalfLife) && CVars.SetFloat(LinearThresholdName, SquaredThreshold);
		FProxyInterpolationError Fading;
		Fading.AccumulateErrorXR(Chaos::FVec3(8.0, 0.0, 0.0), FQuat::Identity, Tick, DurationTicks);
		Fading.UpdateError(Tick, Dt);
		Fading.UpdateError(Tick + 1, Dt);
		const bool bSmoothingAtTwo = Fading.IsErrorSmoothing();
		const double SizeAtTwo = Fading.GetErrorX(1.0f).Size();
		Fading.UpdateError(Tick + 2, Dt);
		const bool bSmoothingAtOne = Fading.IsErrorSmoothing();
		const double SizeAtOne = Fading.GetErrorX(1.0f).Size();
		const bool bDecayedBelowThreshold = Fading.UpdateError(Tick + 3, Dt);
		Check(TEXT("U-MAT-06.10"), bThresholdSet && bSmoothingAtTwo && FMath::IsNearlyEqual(SizeAtTwo, 2.0, 1.e-3) && !bSmoothingAtOne && FMath::IsNearlyEqual(SizeAtOne, 1.0, 1.e-3),
			FString::Printf(TEXT("with the squared threshold %g an offset of %g is smoothing (%d) and one of %g is (%d); expected smoothing at 2 (squared 4) and not at 1 (squared 1)"), SquaredThreshold, SizeAtTwo, bSmoothingAtTwo, SizeAtOne, bSmoothingAtOne));
		Check(TEXT("U-MAT-06.11"), !bDecayedBelowThreshold && FVector(Fading.GetErrorX(1.0f)).IsNearlyZero(0.0) && FVector(Fading.GetErrorX(0.0f)).IsNearlyZero(0.0),
			FString::Printf(TEXT("the update after the offset fell below the threshold decayed (%d) and left %s, expected the offset reset to zero"), bDecayedBelowThreshold, *ToText(Fading.GetErrorX(1.0f))));

		/** The angular threshold alone keeps a rotation offset smoothing: angles 0.4, 0.2, 0.1 against 0.15. */
		const float AngleThreshold = 0.15f;
		const bool bAngleThresholdSet = CVars.SetFloat(AngularHalfLifeName, static_cast<float>(Dt)) && CVars.SetFloat(AngularThresholdName, AngleThreshold);
		FProxyInterpolationError FadingAngle;
		FadingAngle.AccumulateErrorXR(Chaos::FVec3(FVector::ZeroVector), ErrorR, Tick, DurationTicks);
		FadingAngle.UpdateError(Tick, Dt);
		const bool bSmoothingAtFifth = FadingAngle.IsErrorSmoothing();
		const double AngleAtFifth = FadingAngle.GetErrorR(1.0f).GetAngle();
		FadingAngle.UpdateError(Tick + 1, Dt);
		const bool bSmoothingAtTenth = FadingAngle.IsErrorSmoothing();
		const double AngleAtTenth = FadingAngle.GetErrorR(1.0f).GetAngle();
		Check(TEXT("U-MAT-06.12"), bAngleThresholdSet && bSmoothingAtFifth && FMath::IsNearlyEqual(AngleAtFifth, 0.2, AngleTolerance) && !bSmoothingAtTenth && FMath::IsNearlyEqual(AngleAtTenth, 0.1, AngleTolerance),
			FString::Printf(TEXT("with the angle threshold %g an offset of %g rad is smoothing (%d) and one of %g rad is (%d); expected smoothing at 0.2 and not at 0.1"), AngleThreshold, AngleAtFifth, bSmoothingAtFifth, AngleAtTenth, bSmoothingAtTenth));
	});

	Case(TEXT("U-MAT-06.Window Linear decay window"), [this]()
	{
		FScopedNetPhysicsSettings CVars;
		if (!Check(TEXT("U-MAT-06.13"), CVars.SetInt(ExponentialDecayName, 0), TEXT("p.RenderInterp.ApplyExponentialDecay could not be set")))
		{
			return;
		}

		const int32 Tick = 200;
		const int32 DurationTicks = 10;
		const double Dt = 1.0 / 30.0;
		const FVector ErrorX(100.0, -50.0, 20.0);
		const double ErrorAngle = 0.5;
		const FQuat ErrorR(FVector::UpVector, ErrorAngle);

		FProxyInterpolationError Window;
		Window.AccumulateErrorXR(Chaos::FVec3(ErrorX), ErrorR, Tick, DurationTicks);
		Check(TEXT("U-MAT-06.14"), Window.IsErrorSmoothing() && FVector(Window.GetErrorX(1.0f)).Equals(ErrorX, PositionTolerance) && FMath::IsNearlyEqual(Window.GetErrorR(1.0f).GetAngle(), ErrorAngle, AngleTolerance),
			FString::Printf(TEXT("an accepted error %s of %g rad reads %s and %g rad (smoothing %d) before the first update, expected the error itself"), *ToText(ErrorX), ErrorAngle, *ToText(Window.GetErrorX(1.0f)), Window.GetErrorR(1.0f).GetAngle(), Window.IsErrorSmoothing()));

		const bool bDecayedAtTick = Window.UpdateError(Tick, Dt);
		const FVector OffsetAtTick = Window.GetErrorX(1.0f);
		const bool bDecayedWithoutTick = Window.UpdateError(Tick, Dt);
		Check(TEXT("U-MAT-06.15"), bDecayedAtTick && !bDecayedWithoutTick && FVector(Window.GetErrorX(1.0f)).Equals(OffsetAtTick, 0.0),
			FString::Printf(TEXT("the first update decayed (%d) and a second update at the same simulation tick decayed (%d) and left %s after %s; expected one decay per simulation tick"), bDecayedAtTick, bDecayedWithoutTick, *ToText(Window.GetErrorX(1.0f)), *ToText(OffsetAtTick)));

		/** The offset decays over the duration from the tick the error comes from, the one before it is accepted, and is smoothed up to the tick that takes it to zero. */
		const int32 ExpectedEndTick = Tick + DurationTicks;
		const int32 EndTick = FindFirstTickNotSmoothing(Window, Tick, Dt, 3 * DurationTicks);
		LogValue(TEXT("LinearWindowEndTick"), EndTick - Tick);
		Check(TEXT("U-MAT-06.16"), EndTick == ExpectedEndTick && FVector(Window.GetErrorX(1.0f)).IsNearlyZero(PositionTolerance) && FMath::IsNearlyZero(Window.GetErrorR(1.0f).GetAngle(), AngleTolerance),
			FString::Printf(TEXT("an error accepted at tick %d over %d ticks stops smoothing at tick %d with %s left, expected tick %d and nothing left"), Tick, DurationTicks, EndTick, *ToText(Window.GetErrorX(1.0f)), ExpectedEndTick));

		/** A second error is added to what is left, its rotation applied before the one that is left, and the full window starts again. */
		FProxyInterpolationError Restarted;
		Restarted.AccumulateErrorXR(Chaos::FVec3(ErrorX), ErrorR, Tick, DurationTicks);
		const int32 SecondTick = Tick + 4;
		for (int32 UpdateTick = Tick; UpdateTick < SecondTick; ++UpdateTick)
		{
			Restarted.UpdateError(UpdateTick, Dt);
		}
		const FVector LeftX = Restarted.GetErrorX(1.0f);
		const FQuat LeftR = Restarted.GetErrorR(1.0f);
		const FVector SecondErrorX(0.0, 30.0, 0.0);
		const FQuat SecondErrorR(FVector::ForwardVector, 0.2);
		Restarted.AccumulateErrorXR(Chaos::FVec3(SecondErrorX), SecondErrorR, SecondTick, DurationTicks);
		const FVector SumX = Restarted.GetErrorX(1.0f);
		const double RotationDeviation = Restarted.GetErrorR(1.0f).AngularDistance(SecondErrorR * LeftR);
		Check(TEXT("U-MAT-06.17"), !LeftX.IsNearlyZero(PositionTolerance) && SumX.Equals(LeftX + SecondErrorX, PositionTolerance) && RotationDeviation <= AngleTolerance,
			FString::Printf(TEXT("a second error %s on an offset of %s gave %s, and a rotation %g rad away from the second rotation applied before the one left; expected the sum and 0 rad"), *ToText(SecondErrorX), *ToText(LeftX), *ToText(SumX), RotationDeviation));
		const int32 ExpectedRestartedEndTick = SecondTick + DurationTicks;
		const int32 RestartedEndTick = FindFirstTickNotSmoothing(Restarted, SecondTick - 1, Dt, 3 * DurationTicks);
		Check(TEXT("U-MAT-06.18"), RestartedEndTick == ExpectedRestartedEndTick,
			FString::Printf(TEXT("with a second error accepted at tick %d the offset stops smoothing at tick %d, expected the full window again and its end at tick %d"), SecondTick, RestartedEndTick, ExpectedRestartedEndTick));

		/** A window of no ticks takes no error and clears what was there. */
		FProxyInterpolationError NoWindow;
		NoWindow.AccumulateErrorXR(Chaos::FVec3(ErrorX), ErrorR, Tick, 0);
		Check(TEXT("U-MAT-06.19"), !NoWindow.IsErrorSmoothing() && FVector(NoWindow.GetErrorX(1.0f)).IsNearlyZero(0.0) && FMath::IsNearlyZero(NoWindow.GetErrorR(1.0f).GetAngle(), AngleTolerance),
			FString::Printf(TEXT("an error accepted over 0 ticks reads %s (smoothing %d), expected no offset"), *ToText(NoWindow.GetErrorX(1.0f)), NoWindow.IsErrorSmoothing()));
		FProxyInterpolationError Cleared;
		AccumulateAndUpdate(Cleared, ErrorX, Tick, DurationTicks, Dt);
		const bool bHadOffset = Cleared.IsErrorSmoothing() && !FVector(Cleared.GetErrorX(1.0f)).IsNearlyZero(PositionTolerance);
		Cleared.AccumulateErrorXR(Chaos::FVec3(SecondErrorX), FQuat::Identity, Tick + 1, 0);
		Check(TEXT("U-MAT-06.20"), bHadOffset && !Cleared.IsErrorSmoothing() && FVector(Cleared.GetErrorX(1.0f)).IsNearlyZero(0.0),
			FString::Printf(TEXT("an error accepted over 0 ticks on an existing offset (present %d) left %s (smoothing %d), expected the offset cleared"), bHadOffset, *ToText(Cleared.GetErrorX(1.0f)), Cleared.IsErrorSmoothing()));
	});

	Case(TEXT("U-MAT-06b Linear decay values per tick"), [this]()
	{
		FScopedNetPhysicsSettings CVars;
		if (!Check(TEXT("U-MAT-06b.1"), CVars.SetInt(ExponentialDecayName, 0), TEXT("p.RenderInterp.ApplyExponentialDecay could not be set")))
		{
			return;
		}

		const int32 Tick = 300;
		const int32 DurationTicks = 10;
		const double Dt = 1.0 / 30.0;
		const FVector ErrorX(100.0, 0.0, 0.0);
		const double ErrorAngle = 0.5;
		const FQuat ErrorR(FVector::UpVector, ErrorAngle);

		/** An error over a window of N ticks loses one N-th of itself per simulation tick, counted from the tick it comes from. */
		FProxyInterpolationError PerTick;
		PerTick.AccumulateErrorXR(Chaos::FVec3(ErrorX), ErrorR, Tick, DurationTicks);
		double MaxDeviation = 0.0;
		double MaxAngleDeviation = 0.0;
		double ShareAfterOneTick = 0.0;
		double ShareBeforeLastTick = 0.0;
		for (int32 NumElapsed = 1; NumElapsed <= DurationTicks; ++NumElapsed)
		{
			PerTick.UpdateError(Tick - 1 + NumElapsed, Dt);
			const FVector Offset = PerTick.GetErrorX(1.0f);
			MaxDeviation = FMath::Max(MaxDeviation, FVector::Dist(Offset, ErrorX * LinearShare(NumElapsed, DurationTicks)));
			MaxAngleDeviation = FMath::Max(MaxAngleDeviation, FMath::Abs(PerTick.GetErrorR(1.0f).GetAngle() - ErrorAngle * LinearShare(NumElapsed, DurationTicks)));
			if (NumElapsed == 1)
			{
				ShareAfterOneTick = Offset.Size() / ErrorX.Size();
			}
			if (NumElapsed == DurationTicks - 1)
			{
				ShareBeforeLastTick = Offset.Size() / ErrorX.Size();
			}
		}
		LogValue(TEXT("LinearShareAfterOneTick"), ShareAfterOneTick);
		LogValue(TEXT("LinearShareBeforeLastTick"), ShareBeforeLastTick);
		LogValue(TEXT("LinearMaxDeviation"), MaxDeviation);
		Check(TEXT("U-MAT-06b.2"), MaxDeviation <= PositionTolerance && MaxAngleDeviation <= AngleTolerance,
			FString::Printf(TEXT("an error of %g cm and %g rad over %d ticks: %g of it is left after 1 tick and %g after %d ticks, expected %g and %g; the offset differs from Error * (1 - ticks / %d) by up to %g cm and %g rad"),
				ErrorX.Size(), ErrorAngle, DurationTicks, ShareAfterOneTick, ShareBeforeLastTick, DurationTicks - 1, LinearShare(1, DurationTicks), LinearShare(DurationTicks - 1, DurationTicks), DurationTicks, MaxDeviation, MaxAngleDeviation));

		/** The same values when one update covers two simulation ticks. */
		FProxyInterpolationError TwoTicks;
		TwoTicks.AccumulateErrorXR(Chaos::FVec3(ErrorX), ErrorR, Tick, DurationTicks);
		double MaxDeviationTwoTicks = 0.0;
		double ShareAfterTwoTicks = 0.0;
		for (int32 NumElapsed = 2; NumElapsed <= DurationTicks; NumElapsed += 2)
		{
			TwoTicks.UpdateError(Tick - 1 + NumElapsed, Dt);
			const FVector Offset = TwoTicks.GetErrorX(1.0f);
			MaxDeviationTwoTicks = FMath::Max(MaxDeviationTwoTicks, FVector::Dist(Offset, ErrorX * LinearShare(NumElapsed, DurationTicks)));
			if (NumElapsed == 2)
			{
				ShareAfterTwoTicks = Offset.Size() / ErrorX.Size();
			}
		}
		LogValue(TEXT("LinearShareAfterTwoTicksInOneUpdate"), ShareAfterTwoTicks);
		Check(TEXT("U-MAT-06b.3"), MaxDeviationTwoTicks <= PositionTolerance,
			FString::Printf(TEXT("with one update per two ticks %g of the error is left after the first update, expected %g; the offset differs from Error * (1 - ticks / %d) by up to %g cm"),
				ShareAfterTwoTicks, LinearShare(2, DurationTicks), DurationTicks, MaxDeviationTwoTicks));
	});

	Case(TEXT("U-MAT-06 Directional decay"), [this]()
	{
		FScopedNetPhysicsSettings CVars;
		if (!Check(TEXT("U-MAT-06.21"), CVars.SetInt(ExponentialDecayName, 0), TEXT("p.RenderInterp.ApplyExponentialDecay could not be set")))
		{
			return;
		}

		const int32 Tick = 400;
		const int32 DurationTicks = 10;
		const double Dt = 1.0 / 30.0;
		const FVector ErrorX(30.0, 40.0, 0.0);
		const FVector ErrorDirection = ErrorX.GetSafeNormal();
		const FVector Movement(10.0, 0.0, 0.0);
		const float Multiplier = 0.5f;
		const FVector ProjectedMovement = ErrorDirection * FVector::DotProduct(Movement, ErrorDirection);

		/** The step movement projected on the offset, times the multiplier, comes off the offset when it points the same way. */
		FProxyInterpolationError Along;
		AccumulateAndUpdate(Along, ErrorX, Tick, DurationTicks, Dt);
		const FVector Before = Along.GetErrorX(1.0f);
		const bool bDecayedAlong = Along.DirectionalDecay(Chaos::FVec3(Movement), Multiplier);
		const FVector ExpectedAlong = Before - ProjectedMovement * Multiplier;
		Check(TEXT("U-MAT-06.22"), bDecayedAlong && !Before.IsNearlyZero(PositionTolerance) && FVector(Along.GetErrorX(1.0f)).Equals(ExpectedAlong, PositionTolerance),
			FString::Printf(TEXT("a movement %s along an offset %s with multiplier %g decayed (%d) and left %s, expected %s"), *ToText(Movement), *ToText(Before), Multiplier, bDecayedAlong, *ToText(Along.GetErrorX(1.0f)), *ToText(ExpectedAlong)));

		FProxyInterpolationError Against;
		AccumulateAndUpdate(Against, ErrorX, Tick, DurationTicks, Dt);
		const bool bDecayedAgainst = Against.DirectionalDecay(Chaos::FVec3(-Movement), Multiplier);
		Check(TEXT("U-MAT-06.23"), !bDecayedAgainst && FVector(Against.GetErrorX(1.0f)).Equals(Before, 0.0),
			FString::Printf(TEXT("a movement %s against the offset decayed (%d) and left %s, expected no decay and %s"), *ToText(-Movement), bDecayedAgainst, *ToText(Against.GetErrorX(1.0f)), *ToText(Before)));

		FProxyInterpolationError PastZero;
		AccumulateAndUpdate(PastZero, ErrorX, Tick, DurationTicks, Dt);
		const bool bDecayedPastZero = PastZero.DirectionalDecay(Chaos::FVec3(Movement * 100.0), Multiplier);
		Check(TEXT("U-MAT-06.24"), bDecayedPastZero && FVector(PastZero.GetErrorX(1.0f)).IsNearlyZero(0.0),
			FString::Printf(TEXT("a movement of %s along the offset, larger than the offset, decayed (%d) and left %s, expected zero and no overshoot"), *ToText(Movement * 100.0), bDecayedPastZero, *ToText(PastZero.GetErrorX(1.0f))));

		FProxyInterpolationError NoMultiplier;
		AccumulateAndUpdate(NoMultiplier, ErrorX, Tick, DurationTicks, Dt);
		const bool bDecayedNoMultiplier = NoMultiplier.DirectionalDecay(Chaos::FVec3(Movement), 0.0f);
		Check(TEXT("U-MAT-06.25"), !bDecayedNoMultiplier && FVector(NoMultiplier.GetErrorX(1.0f)).Equals(Before, 0.0),
			FString::Printf(TEXT("with the multiplier 0 the movement decayed (%d) and left %s, expected no decay and %s"), bDecayedNoMultiplier, *ToText(NoMultiplier.GetErrorX(1.0f)), *ToText(Before)));

		/** Only after an update that a simulation tick passed in. */
		FProxyInterpolationError NoTick;
		NoTick.AccumulateErrorXR(Chaos::FVec3(ErrorX), FQuat::Identity, Tick, DurationTicks);
		const bool bDecayedNoTick = NoTick.DirectionalDecay(Chaos::FVec3(Movement), Multiplier);
		Check(TEXT("U-MAT-06.26"), !bDecayedNoTick && FVector(NoTick.GetErrorX(1.0f)).Equals(ErrorX, 0.0),
			FString::Printf(TEXT("before any simulation tick passed the movement decayed (%d) and left %s, expected no decay and %s"), bDecayedNoTick, *ToText(NoTick.GetErrorX(1.0f)), *ToText(ErrorX)));

		/** A setting on the object itself replaces the multiplier it is called with. */
		const float OwnMultiplier = 0.25f;
		FProxyInterpolationError OwnSetting;
		OwnSetting.GetOrCreateErrorInterpolationSettings().ErrorDirectionalDecayMultiplier = OwnMultiplier;
		AccumulateAndUpdate(OwnSetting, ErrorX, Tick, DurationTicks, Dt);
		const FVector BeforeOwn = OwnSetting.GetErrorX(1.0f);
		const bool bDecayedOwn = OwnSetting.DirectionalDecay(Chaos::FVec3(Movement), 1.0f);
		const FVector ExpectedOwn = BeforeOwn - ProjectedMovement * OwnMultiplier;
		Check(TEXT("U-MAT-06.27"), bDecayedOwn && FVector(OwnSetting.GetErrorX(1.0f)).Equals(ExpectedOwn, PositionTolerance),
			FString::Printf(TEXT("with its own multiplier %g and called with 1 the movement decayed (%d) and left %s, expected %s"), OwnMultiplier, bDecayedOwn, *ToText(OwnSetting.GetErrorX(1.0f)), *ToText(ExpectedOwn)));
	});

	Case(TEXT("U-MAT-06 Velocity correction steps along the stored velocity"), [this]()
	{
		FScopedNetPhysicsSettings CVars;
		if (!Check(TEXT("U-MAT-06.28"), CVars.SetInt(ExponentialDecayName, 0), TEXT("p.RenderInterp.ApplyExponentialDecay could not be set")))
		{
			return;
		}

		const int32 Tick = 500;
		const int32 DurationTicks = 10;
		const int32 VelocityTicks = 6;
		const double Dt = 1.0 / 30.0;
		const FVector ErrorX(50.0, 0.0, 0.0);
		const FVector Velocity(300.0, 0.0, -60.0);
		const FVector Position(1000.0, 2000.0, 50.0);

		FProxyInterpolationErrorVelocity Smoothing;
		Smoothing.AccumulateErrorXR(Chaos::FVec3(ErrorX), FQuat::Identity, Tick, DurationTicks);
		Smoothing.SetVelocitySmoothing(Chaos::FVec3(Velocity), Chaos::FVec3(Position), VelocityTicks);
		Check(TEXT("U-MAT-06.29"), Smoothing.GetInterpolationType() == EProxyInterpolationType::ErrorVelocity && Smoothing.IsErrorVelocitySmoothing()
			&& FMath::IsNearlyEqual(Smoothing.GetErrorVelocitySmoothingAlpha(VelocityTicks), 1.0f, 1.e-6f) && FVector(Smoothing.GetErrorVelocitySmoothingX(1.0f)).Equals(Position, PositionTolerance),
			FString::Printf(TEXT("after storing a velocity and position over %d ticks the weight is %g and the position %s (smoothing %d), expected 1 and %s"), VelocityTicks, Smoothing.GetErrorVelocitySmoothingAlpha(VelocityTicks), *ToText(Smoothing.GetErrorVelocitySmoothingX(1.0f)), Smoothing.IsErrorVelocitySmoothing(), *ToText(Position)));

		/** Each simulation tick moves the stored position on by the stored velocity and lowers the weight by one tick of the duration. */
		double MaxDeviation = 0.0;
		double MaxWeightDeviation = 0.0;
		int32 NumTicksSmoothing = 0;
		for (int32 NumElapsed = 1; NumElapsed <= VelocityTicks; ++NumElapsed)
		{
			Smoothing.UpdateError(Tick - 1 + NumElapsed, Dt);
			MaxDeviation = FMath::Max(MaxDeviation, FVector::Dist(Smoothing.GetErrorVelocitySmoothingX(1.0f), Position + Velocity * (NumElapsed * Dt)));
			MaxDeviation = FMath::Max(MaxDeviation, FVector::Dist(Smoothing.GetErrorVelocitySmoothingX(0.0f), Position + Velocity * ((NumElapsed - 1) * Dt)));
			MaxWeightDeviation = FMath::Max(MaxWeightDeviation, FMath::Abs(static_cast<double>(Smoothing.GetErrorVelocitySmoothingAlpha(VelocityTicks)) - static_cast<double>(VelocityTicks - NumElapsed) / VelocityTicks));
			NumTicksSmoothing += Smoothing.IsErrorVelocitySmoothing() ? 1 : 0;
		}
		Check(TEXT("U-MAT-06.30"), MaxDeviation <= PositionTolerance,
			FString::Printf(TEXT("over %d ticks the stored position differs from Position + Velocity * t by up to %g cm"), VelocityTicks, MaxDeviation));
		Check(TEXT("U-MAT-06.31"), MaxWeightDeviation <= 1.e-6 && NumTicksSmoothing == VelocityTicks - 1 && !Smoothing.IsErrorVelocitySmoothing(),
			FString::Printf(TEXT("over %d ticks the weight differs from (1 - ticks / %d) by up to %g and the velocity correction is active after %d of the updates, expected it active until the last"), VelocityTicks, VelocityTicks, MaxWeightDeviation, NumTicksSmoothing));

		/** The same when one update covers two simulation ticks. */
		FProxyInterpolationErrorVelocity TwoTicks;
		TwoTicks.AccumulateErrorXR(Chaos::FVec3(ErrorX), FQuat::Identity, Tick, DurationTicks);
		TwoTicks.SetVelocitySmoothing(Chaos::FVec3(Velocity), Chaos::FVec3(Position), VelocityTicks);
		TwoTicks.UpdateError(Tick + 1, Dt);
		const FVector ExpectedTwoTicks = Position + Velocity * (2.0 * Dt);
		Check(TEXT("U-MAT-06.32"), FVector(TwoTicks.GetErrorVelocitySmoothingX(1.0f)).Equals(ExpectedTwoTicks, PositionTolerance) && FMath::IsNearlyEqual(static_cast<double>(TwoTicks.GetErrorVelocitySmoothingAlpha(VelocityTicks)), static_cast<double>(VelocityTicks - 2) / VelocityTicks, 1.e-6),
			FString::Printf(TEXT("one update over two ticks left the position %s and the weight %g, expected %s and %g"), *ToText(TwoTicks.GetErrorVelocitySmoothingX(1.0f)), TwoTicks.GetErrorVelocitySmoothingAlpha(VelocityTicks), *ToText(ExpectedTwoTicks), static_cast<double>(VelocityTicks - 2) / VelocityTicks));
	});

	Case(TEXT("U-MAT-06.Accept Accept test and snap limit.ByBehaviour"), [this]()
	{
		UWorld* World = SetUpClientWorld();
		if (World == nullptr)
		{
			return;
		}
		/** 7.8 ticks at 30 Hz: rounded to whole ticks it is 8, rounded down 7. */
		const float Duration = 0.26f;
		const float MaximumDistance = 100.0f;
		const float DesyncTime = 0.5f;
		const float VelocityDuration = 0.22f;
		FScopedNetPhysicsSettings& CVars = Fixture.GetSettings();
		const bool bCVarsSet = CVars.SetInt(ExponentialDecayName, 0) && CVars.SetInt(VelocityCorrectionName, 0) && CVars.SetInt(SnapToLatestName, 0) && CVars.SetFloat(DurationName, Duration)
			&& CVars.SetFloat(MaximumDistanceName, MaximumDistance) && CVars.SetFloat(DesyncTimeName, DesyncTime) && CVars.SetFloat(DirectionalMultiplierName, 0.0f) && CVars.SetFloat(VelocityDurationName, VelocityDuration);
		if (!Check(TEXT("U-MAT-06.33"), bCVarsSet, TEXT("the render interpolation console variables could not be set")))
		{
			return;
		}

		const int32 NumBodies = 10;
		const TArray<Chaos::FSingleParticlePhysicsProxy*> Proxies = SpawnBodies(*World, NumBodies);
		FPhysScene* Scene = World->GetPhysicsScene();
		Chaos::FPhysicsSolver* Solver = Scene ? Scene->GetSolver() : nullptr;
		if (!Check(TEXT("U-MAT-06.34"), Solver != nullptr && Proxies.Num() == NumBodies && !Proxies.Contains(nullptr), TEXT("the owner's world has no solver or a spawned body has no physics proxy")))
		{
			return;
		}
		CA_ASSUME(Solver != nullptr);
		const double Dt = Solver->GetAsyncDeltaTime();
		const int32 Tick = Solver->GetMarshallingManager().GetInternalStep_External();
		const int32 SyncTimestamp = Solver->GetMarshallingManager().GetExternalTimestamp_External();
		LogValue(TEXT("AsyncDt"), Dt);

		FHandMadePull Small;
		Small.ErrorX = FVector(36.0, 48.0, 0.0);
		FHandMadePull Large;
		Large.ErrorX = FVector(300.0, 400.0, 0.0);
		/** Across the error, to show that only the speed counts: 1100 cm/s for 0.5 s is 550 cm, 900 cm/s is 450 cm. */
		const FVector FastVelocity(0.0, 0.0, 1100.0);
		const FVector SlowVelocity(0.0, 0.0, 900.0);

		const FPullOutcome Accepted = PullOnce(*Proxies[0], Small, Dt, SyncTimestamp);
		Check(TEXT("U-MAT-06.35"), Accepted.Type == EProxyInterpolationType::ErrorLinear,
			FString::Printf(TEXT("the first error with velocity correction off made interpolation data of type %d, expected the linear error type %d"), static_cast<int32>(Accepted.Type), static_cast<int32>(EProxyInterpolationType::ErrorLinear)));
		Check(TEXT("U-MAT-06.36"), IsAccepted(Accepted, Small.ErrorX) && !Accepted.Offset.IsNearlyZero(PositionTolerance),
			FString::Printf(TEXT("an error of %g cm under the limit of %g cm: smoothing %d, offset %s at the previous result and %s at the next, rendered %s on physics %s; expected the error as the offset at the previous result and the rendered pose off by the offset"),
				Small.ErrorX.Size(), MaximumDistance, Accepted.bSmoothing, *ToText(Accepted.OffsetPrevious), *ToText(Accepted.Offset), *ToText(Accepted.RenderedX), *ToText(Accepted.PhysicsX)));

		/** Char.: an error over the limit is dropped, not clamped, and an offset still decaying is left as it is. */
		const FPullOutcome DroppedOnOffset = PullOnce(*Proxies[0], Large, Dt, SyncTimestamp);
		Check(TEXT("U-MAT-06.37"), DroppedOnOffset.bSmoothing && DroppedOnOffset.Offset.Equals(Accepted.Offset, PositionTolerance),
			FString::Printf(TEXT("an error of %g cm over the limit on a body with the offset %s: smoothing %d, offset %s; pinned: the earlier offset unchanged"), Large.ErrorX.Size(), *ToText(Accepted.Offset), DroppedOnOffset.bSmoothing, *ToText(DroppedOnOffset.Offset)));

		FHandMadePull Reset = Small;
		Reset.bResetError = true;
		const FPullOutcome AfterReset = PullOnce(*Proxies[0], Reset, Dt, SyncTimestamp);
		Check(TEXT("U-MAT-06.38"), IsDropped(AfterReset),
			FString::Printf(TEXT("an error entry marked for reset left smoothing %d, offset %s, rendered %s on physics %s; expected no offset and the rendered pose on the physics pose"), AfterReset.bSmoothing, *ToText(AfterReset.Offset), *ToText(AfterReset.RenderedX), *ToText(AfterReset.PhysicsX)));

		/** Char.: the rendered pose jumps by the whole error. */
		const FPullOutcome Dropped = PullOnce(*Proxies[1], Large, Dt, SyncTimestamp);
		Check(TEXT("U-MAT-06.39"), Dropped.Type == EProxyInterpolationType::ErrorLinear && IsDropped(Dropped),
			FString::Printf(TEXT("an error of %g cm over the limit of %g cm on a body at rest: smoothing %d, offset %s, rendered %s on physics %s; pinned: no offset"), Large.ErrorX.Size(), MaximumDistance, Dropped.bSmoothing, *ToText(Dropped.Offset), *ToText(Dropped.RenderedX), *ToText(Dropped.PhysicsX)));

		FHandMadePull LargeSlow = Large;
		LargeSlow.PreviousVelocity = SlowVelocity;
		LargeSlow.NextVelocity = SlowVelocity;
		const FPullOutcome DroppedSlow = PullOnce(*Proxies[1], LargeSlow, Dt, SyncTimestamp);
		Check(TEXT("U-MAT-06.40"), IsDropped(DroppedSlow),
			FString::Printf(TEXT("an error of %g cm at %g cm/s with a desync time of %g s (%g cm): smoothing %d, offset %s; expected it dropped"), Large.ErrorX.Size(), SlowVelocity.Size(), DesyncTime, SlowVelocity.Size() * DesyncTime, DroppedSlow.bSmoothing, *ToText(DroppedSlow.Offset)));

		/** The speed limit takes the velocity of the game thread body, of the previous result or of the next result. */
		FHandMadePull LargeFastPrevious = Large;
		LargeFastPrevious.PreviousVelocity = FastVelocity;
		const FPullOutcome AcceptedPrevious = PullOnce(*Proxies[2], LargeFastPrevious, Dt, SyncTimestamp);
		FHandMadePull LargeFastNext = Large;
		LargeFastNext.NextVelocity = FastVelocity;
		const FPullOutcome AcceptedNext = PullOnce(*Proxies[3], LargeFastNext, Dt, SyncTimestamp);
		Proxies[4]->GetGameThreadAPI().SetV(Chaos::FVec3(FastVelocity));
		const FPullOutcome AcceptedBody = PullOnce(*Proxies[4], Large, Dt, SyncTimestamp);
		Check(TEXT("U-MAT-06.41"), IsAccepted(AcceptedPrevious, Large.ErrorX) && IsAccepted(AcceptedNext, Large.ErrorX) && IsAccepted(AcceptedBody, Large.ErrorX),
			FString::Printf(TEXT("an error of %g cm at %g cm/s with a desync time of %g s (%g cm) was accepted for the previous result's velocity %d, the next result's %d and the body's %d; expected all three"),
				Large.ErrorX.Size(), FastVelocity.Size(), DesyncTime, FastVelocity.Size() * DesyncTime, IsAccepted(AcceptedPrevious, Large.ErrorX), IsAccepted(AcceptedNext, Large.ErrorX), IsAccepted(AcceptedBody, Large.ErrorX)));

		/** One smoothing window measured in ticks, and the offset one pull leaves without directional decay. */
		const FPullOutcome Windowed = PullOnce(*Proxies[8], Small, Dt, SyncTimestamp);
		const int32 DurationTicks = FMath::RoundToInt32(Duration / Dt);
		const int32 EndTick = FindFirstTickNotSmoothing(*Proxies[8]->GetInterpolationData(), Tick, Dt, 60);
		LogValue(TEXT("DurationTicks"), DurationTicks);
		LogValue(TEXT("WindowEndTick"), EndTick - Tick);
		Check(TEXT("U-MAT-06.42"), EndTick == Tick + DurationTicks,
			FString::Printf(TEXT("an error accepted at tick %d with a duration of %g s at a step of %g s stops smoothing at tick %d, expected the duration rounded to whole ticks, %d, after the tick it is accepted on, tick %d"), Tick, Duration, Dt, EndTick, DurationTicks, Tick + DurationTicks));

		const float Multiplier = 0.5f;
		const double MovementSize = 20.0;
		FHandMadePull Moving = Small;
		Moving.Movement = Small.ErrorX.GetSafeNormal() * MovementSize;
		const bool bMultiplierSet = CVars.SetFloat(DirectionalMultiplierName, Multiplier);
		const FPullOutcome Directional = PullOnce(*Proxies[7], Moving, Dt, SyncTimestamp);
		const bool bMultiplierCleared = CVars.SetFloat(DirectionalMultiplierName, 0.0f);
		const FVector ExpectedDirectional = Windowed.Offset - Small.ErrorX.GetSafeNormal() * (MovementSize * Multiplier);
		Check(TEXT("U-MAT-06.43"), bMultiplierSet && bMultiplierCleared && Directional.Offset.Equals(ExpectedDirectional, PositionTolerance),
			FString::Printf(TEXT("with the directional multiplier %g and a step of %g cm along the error the offset is %s; without it %s; expected %g cm less, %s"), Multiplier, MovementSize, *ToText(Directional.Offset), *ToText(Windowed.Offset), MovementSize * Multiplier, *ToText(ExpectedDirectional)));

		/** With the desync time at 0 the speed does not count; with the distance limit at 0 no error is too large. */
		const bool bDesyncTimeCleared = CVars.SetFloat(DesyncTimeName, 0.0f);
		const FPullOutcome DroppedWithoutSpeedLimit = PullOnce(*Proxies[1], LargeFastPrevious, Dt, SyncTimestamp);
		Check(TEXT("U-MAT-06.44"), bDesyncTimeCleared && IsDropped(DroppedWithoutSpeedLimit),
			FString::Printf(TEXT("with a desync time of 0 an error of %g cm at %g cm/s: smoothing %d, offset %s; expected it dropped"), Large.ErrorX.Size(), FastVelocity.Size(), DroppedWithoutSpeedLimit.bSmoothing, *ToText(DroppedWithoutSpeedLimit.Offset)));
		const bool bDistanceCleared = CVars.SetFloat(MaximumDistanceName, 0.0f);
		const FPullOutcome AcceptedWithoutLimit = PullOnce(*Proxies[5], Large, Dt, SyncTimestamp);
		Check(TEXT("U-MAT-06.45"), bDistanceCleared && IsAccepted(AcceptedWithoutLimit, Large.ErrorX),
			FString::Printf(TEXT("with a distance limit of 0 an error of %g cm on a body at rest: smoothing %d, offset %s at the previous result; expected it accepted"), Large.ErrorX.Size(), AcceptedWithoutLimit.bSmoothing, *ToText(AcceptedWithoutLimit.OffsetPrevious)));
		const bool bLimitsRestored = CVars.SetFloat(MaximumDistanceName, MaximumDistance) && CVars.SetFloat(DesyncTimeName, DesyncTime);

		/** Velocity correction on: the first error makes the velocity type, which keeps the body's velocity and position of that moment. */
		const bool bVelocityCorrectionSet = CVars.SetInt(VelocityCorrectionName, 1);
		const FVector BodyVelocity(300.0, 0.0, -60.0);
		Proxies[6]->GetGameThreadAPI().SetV(Chaos::FVec3(BodyVelocity));
		const FVector BodyX = Proxies[6]->GetGameThreadAPI().X();
		const FPullOutcome WithVelocity = PullOnce(*Proxies[6], Small, Dt, SyncTimestamp);
		const FProxyInterpolationBase* VelocityData = Proxies[6]->GetInterpolationData();
		const int32 VelocityTicks = FMath::FloorToInt32(VelocityDuration / Dt);
		Check(TEXT("U-MAT-06.46"), bLimitsRestored && bVelocityCorrectionSet && WithVelocity.Type == EProxyInterpolationType::ErrorVelocity && WithVelocity.bSmoothing && WithVelocity.OffsetPrevious.Equals(Small.ErrorX, PositionTolerance),
			FString::Printf(TEXT("the first error with velocity correction on made interpolation data of type %d (smoothing %d), expected the velocity error type %d holding the error"), static_cast<int32>(WithVelocity.Type), WithVelocity.bSmoothing, static_cast<int32>(EProxyInterpolationType::ErrorVelocity)));
		const FVector StoredPrevious = VelocityData->GetErrorVelocitySmoothingX(0.0f);
		const FVector StoredNext = VelocityData->GetErrorVelocitySmoothingX(1.0f);
		const double Weight = VelocityData->GetErrorVelocitySmoothingAlpha(VelocityTicks);
		Check(TEXT("U-MAT-06.47"), VelocityData->IsErrorVelocitySmoothing() && StoredPrevious.Equals(BodyX, PositionTolerance) && StoredNext.Equals(BodyX + BodyVelocity * Dt, PositionTolerance)
			&& FMath::IsNearlyEqual(Weight, static_cast<double>(VelocityTicks - 1) / VelocityTicks, 1.e-6),
			FString::Printf(TEXT("after the pull the stored position is %s at the previous result and %s at the next with the weight %g; expected the body's %s, that plus one step at %s, and (1 - 1 / %d) for a smoothing duration of %g s"),
				*ToText(StoredPrevious), *ToText(StoredNext), Weight, *ToText(BodyX), *ToText(BodyVelocity), VelocityTicks, VelocityDuration));

		/** Measured only: the window the default duration gives at this step. */
		if (CVars.SetInt(VelocityCorrectionName, 0) && CVars.SetFloat(DurationName, 0.3f))
		{
			PullOnce(*Proxies[9], Small, Dt, SyncTimestamp);
			const int32 DefaultEndTick = FindFirstTickNotSmoothing(*Proxies[9]->GetInterpolationData(), Tick, Dt, 60);
			LogValue(TEXT("WindowTicksAtDefaultDuration"), DefaultEndTick - (Tick - 1));
		}
	});

	Case(TEXT("U-MAT-06.Append Append rule.ByBehaviour"), [this]()
	{
		const double Dt = 1.0 / 30.0;
		const FVector OlderError(10.0, 0.0, 0.0);
		const FVector NewerError(30.0, 0.0, 0.0);
		const FVector OnlyOlderError(0.0, 20.0, 0.0);
		const FVector OnlyNewerError(0.0, 0.0, 40.0);
		const TUniquePtr<Chaos::FSingleParticlePhysicsProxy> InBoth = MakeKeyProxy();
		const TUniquePtr<Chaos::FSingleParticlePhysicsProxy> InOlder = MakeKeyProxy();
		const TUniquePtr<Chaos::FSingleParticlePhysicsProxy> InNewer = MakeKeyProxy();
		const TUniquePtr<Chaos::FSingleParticlePhysicsProxy> ResetInOlder = MakeKeyProxy();
		const FQuat OlderRotation(FVector::UpVector, 0.2);
		const FQuat NewerRotation(FVector::ForwardVector, 0.3);
		Chaos::FDirtyRigidParticleReplicationErrorData OlderOfBoth = MakeError(OlderError);
		OlderOfBoth.ErrorR = OlderRotation;
		Chaos::FDirtyRigidParticleReplicationErrorData NewerOfBoth = MakeError(NewerError);
		NewerOfBoth.ErrorR = NewerRotation;
		Chaos::FDirtyRigidParticleReplicationErrorData OlderReset = MakeError(FVector::ZeroVector);
		OlderReset.bResetError = true;

		/** Two results finished before one pull, as after two resimulations between two game frames. */
		Chaos::FChaosMarshallingManager Marshalling;
		Chaos::FChaosResultsManager ResultsManager(Marshalling);
		Chaos::FPullPhysicsData* Older = Marshalling.GetCurrentPullData_Internal();
		Older->DirtyRigidErrors.Add(InBoth.Get(), OlderOfBoth);
		Older->DirtyRigidErrors.Add(InOlder.Get(), MakeError(OnlyOlderError));
		Older->DirtyRigidErrors.Add(ResetInOlder.Get(), OlderReset);
		Marshalling.FinalizePullData_Internal(1, 0.0, Dt);
		Chaos::FPullPhysicsData* Newer = Marshalling.GetCurrentPullData_Internal();
		Newer->DirtyRigidErrors.Add(InBoth.Get(), NewerOfBoth);
		Newer->DirtyRigidErrors.Add(InNewer.Get(), MakeError(OnlyNewerError));
		Newer->DirtyRigidErrors.Add(ResetInOlder.Get(), MakeError(NewerError));
		Marshalling.FinalizePullData_Internal(2, Dt, Dt);

		const TArray<const Chaos::FChaosInterpolationResults*> Results = ResultsManager.PullAsyncPhysicsResults_External(1.5 * Dt);
		const Chaos::FPullPhysicsData* Next = Results.Num() > 0 ? Results[0]->Next : nullptr;
		if (!Check(TEXT("U-MAT-06.48"), Next != nullptr && Next == Newer && Results[0]->Prev == Older,
			FString::Printf(TEXT("a pull in the second of two finished results gave %d channels and not the first result as previous and the second as next"), Results.Num())))
		{
			return;
		}
		CA_ASSUME(Next != nullptr);
		Check(TEXT("U-MAT-06.49"), HasError(*Next, InOlder.Get(), OnlyOlderError) && HasError(*Next, InNewer.Get(), OnlyNewerError) && Next->DirtyRigidErrors.Num() == 4,
			FString::Printf(TEXT("the next result holds %d errors, %s for the body only in the older result and %s for the body only in the newer; expected 4 errors, %s carried over and %s kept"),
				Next->DirtyRigidErrors.Num(), *ErrorText(*Next, InOlder.Get()), *ErrorText(*Next, InNewer.Get()), *ToText(OnlyOlderError), *ToText(OnlyNewerError)));
		/** A body with an error in both results keeps both: the newer error comes on top of the older one, its rotation applied before the older rotation. */
		const Chaos::FDirtyRigidParticleReplicationErrorData* BothError = Next->DirtyRigidErrors.Find(InBoth.Get());
		const double BothRotationDeviation = BothError ? BothError->ErrorR.AngularDistance(NewerRotation * OlderRotation) : -1.0;
		Check(TEXT("U-MAT-06.50"), HasError(*Next, InBoth.Get(), OlderError + NewerError) && BothError != nullptr && !BothError->bResetError && BothRotationDeviation >= 0.0 && BothRotationDeviation <= AngleTolerance,
			FString::Printf(TEXT("for a body with the error %s in the older result and %s in the newer the next result holds %s, with a rotation %g rad from the newer rotation applied before the older; expected the sum %s and 0 rad"),
				*ToText(OlderError), *ToText(NewerError), *ErrorText(*Next, InBoth.Get()), BothRotationDeviation, *ToText(OlderError + NewerError)));
		/** A reset in the older result is not lost to an error in the newer one. */
		const Chaos::FDirtyRigidParticleReplicationErrorData* ResetError = Next->DirtyRigidErrors.Find(ResetInOlder.Get());
		Check(TEXT("U-MAT-06.51"), ResetError != nullptr && ResetError->bResetError,
			FString::Printf(TEXT("for a body with a reset in the older result and an error in the newer the next result holds an entry %d that asks for a reset %d; expected both"), ResetError != nullptr ? 1 : 0, (ResetError != nullptr && ResetError->bResetError) ? 1 : 0));
	});
}

UWorld* FNetPhysUnitMathErrorSpec::SetUpClientWorld()
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(FNetPhysCaseContext())))
	{
		return nullptr;
	}
	return Fixture.GetClientWorld(0);
}

TArray<Chaos::FSingleParticlePhysicsProxy*> FNetPhysUnitMathErrorSpec::SpawnBodies(UWorld& World, int32 NumBodies)
{
	TArray<UStaticMeshComponent*> Meshes;
	for (int32 BodyIndex = 0; BodyIndex < NumBodies; ++BodyIndex)
	{
		AStaticMeshActor* Actor = World.SpawnActor<AStaticMeshActor>();
		UStaticMeshComponent* Mesh = Actor->GetStaticMeshComponent();
		Mesh->SetMobility(EComponentMobility::Movable);
		Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
		Actor->SetActorLocation(FVector(0.0, 1000.0 * BodyIndex, 1000.0));
		Mesh->SetEnableGravity(false);
		Mesh->SetSimulatePhysics(true);
		Meshes.Add(Mesh);
	}
	Fixture.TickFrames(3);

	TArray<Chaos::FSingleParticlePhysicsProxy*> Proxies;
	for (int32 BodyIndex = 0; BodyIndex < NumBodies; ++BodyIndex)
	{
		const FBodyInstance* BodyInstance = Meshes[BodyIndex]->GetBodyInstance();
		Proxies.Add(BodyInstance ? BodyInstance->GetPhysicsActor() : nullptr);
	}
	return Proxies;
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
