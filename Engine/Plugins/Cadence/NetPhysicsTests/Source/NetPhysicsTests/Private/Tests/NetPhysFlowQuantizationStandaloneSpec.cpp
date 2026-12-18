// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Math/Rotator.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Quantization in a standalone world: per-step quantization takes registrations there only when it is forced to. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowQuantizationStandaloneSpec, "Flow.Quantization", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** QNT-03c with the standalone registrations forced as given; its control runs it without. */
	void RunStandalone(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bForcedInStandalone);
	/** True when Value times Scale is a whole number within the thousandth the engine's own grid check allows. */
	static bool IsOnGrid(const FVector& Value, double Scale);
	/** The body's rows from a server frame on that start off the 1/128 grid in location or a velocity, or off the 16 bit grid of the rotation's angles. */
	int32 CountRowsOffGrid(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32& OutNumRows) const;

	static constexpr int32 StandaloneWorld = 0;
	/** Steps per unit of the two decimals level: the scale of the replicated movement on the wire. */
	static constexpr double TwoDecimalsScale = 128.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowQuantizationStandaloneSpec)

void FNetPhysFlowQuantizationStandaloneSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("QNT-03c In standalone with the force variable"), [this, Context]()
		{
			RunStandalone(Context, /*bForcedInStandalone*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("QNT-03c"), { TEXT("QNT-03c.1") }, [this, Context]()
		{
			RunStandalone(Context, /*bForcedInStandalone*/ false);
		}, ENetPhysHostCapability::Body);
	});
}

bool FNetPhysFlowQuantizationStandaloneSpec::IsOnGrid(const FVector& Value, double Scale)
{
	const FVector Scaled = Value * Scale;
	return FMath::Abs(Scaled.X - FMath::RoundToDouble(Scaled.X)) <= 1.0e-3 && FMath::Abs(Scaled.Y - FMath::RoundToDouble(Scaled.Y)) <= 1.0e-3 && FMath::Abs(Scaled.Z - FMath::RoundToDouble(Scaled.Z)) <= 1.0e-3;
}

int32 FNetPhysFlowQuantizationStandaloneSpec::CountRowsOffGrid(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32& OutNumRows) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(StandaloneWorld, Body.Index);
	/** One step of an angle sent as 16 bits, in degrees; the hundredth of a step is what the engine's own check allows. */
	const double RotationStepDegrees = 360.0 / 65536.0;
	int32 NumOff = 0;
	OutNumRows = 0;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= LatestServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (!Recorder.FindState(StandaloneWorld, Body.Index, ServerFrame, ENetPhysPass::Last, Row))
		{
			continue;
		}
		++OutNumRows;
		const FRotator Angles = Row.Rotation.Rotator();
		const FVector AngleSteps = FVector(Angles.Pitch, Angles.Yaw, Angles.Roll) / RotationStepDegrees;
		const bool bRotationOnGrid = FMath::Abs(AngleSteps.X - FMath::RoundToDouble(AngleSteps.X)) <= 1.0e-2 && FMath::Abs(AngleSteps.Y - FMath::RoundToDouble(AngleSteps.Y)) <= 1.0e-2 && FMath::Abs(AngleSteps.Z - FMath::RoundToDouble(AngleSteps.Z)) <= 1.0e-2;
		const bool bOnGrid = IsOnGrid(Row.Position, TwoDecimalsScale) && IsOnGrid(Row.LinearVelocity, TwoDecimalsScale) && IsOnGrid(FMath::RadiansToDegrees(Row.AngularVelocity), TwoDecimalsScale) && bRotationOnGrid;
		NumOff += bOnGrid ? 0 : 1;
	}
	return NumOff;
}

void FNetPhysFlowQuantizationStandaloneSpec::RunStandalone(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bForcedInStandalone)
{
	using namespace UE::NetPhysics::Tests;

	/** A grid drift is logged as an error, which fails the case: no check of its own. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.Worlds.bStandalone = true;
	Options.CVars.Add({ TEXT("np2.Quantization.Enabled"), TEXT("1") });
	Options.CVars.Add({ TEXT("np2.Quantization.ForceEnabledInStandalone"), bForcedInStandalone ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	/** No gravity or damping: the body drifts and turns under the scripted push and its own spin, through values off every grid. */
	FNetPhysBodyParams DriftingParams;
	DriftingParams.Location = FVector(0.0, 0.0, 300.0);
	DriftingParams.LocationQuantization = EVectorQuantization::RoundTwoDecimals;
	DriftingParams.VelocityQuantization = EVectorQuantization::RoundTwoDecimals;
	DriftingParams.RotationQuantization = ERotatorQuantization::ShortComponents;
	DriftingParams.bEnableGravity = false;
	DriftingParams.LinearDamping = 0.0f;
	DriftingParams.AngularVelocity = FVector(10.0, 20.0, 30.0);
	const FNetPhysBodyId DriftingBody = Host.SpawnBody(DriftingParams);

	/** A body that falls a little, lands and goes to sleep. */
	FNetPhysBodyParams RestingParams;
	RestingParams.Location = FVector(0.0, 600.0, Host.GetBodyHalfHeight() + 20.0);
	RestingParams.LocationQuantization = EVectorQuantization::RoundTwoDecimals;
	RestingParams.VelocityQuantization = EVectorQuantization::RoundTwoDecimals;
	RestingParams.RotationQuantization = ERotatorQuantization::ShortComponents;
	RestingParams.bAllowSleep = true;
	const FNetPhysBodyId RestingBody = Host.SpawnBody(RestingParams);
	if (!Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(10);

	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(StandaloneWorld) + 5;
	FNetPhysScriptedForce Push;
	Push.BodyIndex = DriftingBody.Index;
	Push.Acceleration = FVector(37.3, 11.7, 5.1);
	Push.StartServerFrame = ScriptStartFrame;
	Push.EndServerFrame = ScriptStartFrame + 60;
	Recorder.AddScriptedForce(Push);
	Fixture.TickPhysicsFrames(185);

	FNetPhysStateRow FirstRow;
	FNetPhysStateRow LastRow;
	FNetPhysStateRow RestingRow;
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(StandaloneWorld, DriftingBody.Index);
	const bool bDrifted = Recorder.FindState(StandaloneWorld, DriftingBody.Index, ScriptStartFrame, ENetPhysPass::Last, FirstRow) && Recorder.FindState(StandaloneWorld, DriftingBody.Index, LatestServerFrame, ENetPhysPass::Last, LastRow)
		&& FVector::Dist(FirstRow.Position, LastRow.Position) > 100.0;
	const bool bSleeps = Recorder.FindState(StandaloneWorld, RestingBody.Index, LatestServerFrame, ENetPhysPass::Last, RestingRow) && RestingRow.bSleeping;
	Check(TEXT("QNT-03c.Script"), bDrifted && bSleeps, FString::Printf(TEXT("the pushed body drifted %.1f cm (more than 100 expected) and the dropped body is asleep at the end (%d)"), FVector::Dist(FirstRow.Position, LastRow.Position), RestingRow.bSleeping ? 1 : 0));

	int32 NumDriftingRows = 0;
	int32 NumRestingRows = 0;
	const int32 NumDriftingOff = CountRowsOffGrid(DriftingBody, ScriptStartFrame, NumDriftingRows);
	const int32 NumRestingOff = CountRowsOffGrid(RestingBody, ScriptStartFrame, NumRestingRows);
	LogValue(TEXT("DriftingRowsOffGrid"), NumDriftingOff);
	LogValue(TEXT("RestingRowsOffGrid"), NumRestingOff);
	Check(TEXT("QNT-03c.1"), NumDriftingRows >= 170 && NumDriftingOff == 0 && NumRestingRows >= 170 && NumRestingOff == 0,
		FString::Printf(TEXT("in the standalone world the drifting body starts %d of %d steps off its grids and the body that lands and sleeps %d of %d, none expected: the registration is taken and every step snaps"), NumDriftingOff, NumDriftingRows, NumRestingOff, NumRestingRows));

	const int32 NumResims = Recorder.NumResims(StandaloneWorld);
	Check(TEXT("QNT-03c.2"), NumResims == 0, FString::Printf(TEXT("the standalone world resimulated %d times, none expected"), NumResims));

	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
