// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Math/Rotator.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Quantization: per-step quantization, which snaps a replicated body to the grid of its replicated movement after every physics step on server and clients. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowQuantizationSpec, "Flow.Quantization", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** How many of a body's rows in one world are off a grid, per quantity. */
	struct FGridCount
	{
		int32 NumRows = 0;
		int32 NumOffLocation = 0;
		int32 NumOffLinearVelocity = 0;
		int32 NumOffAngularVelocity = 0;
		int32 NumOffRotation = 0;
		int32 NumSleeping = 0;

		int32 GetNumOff() const
		{
			return NumOffLocation + NumOffLinearVelocity + NumOffAngularVelocity + NumOffRotation;
		}
	};

	UE::NetPhysics::Tests::FNetPhysFixtureOptions MakeQuantizationOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bQuantization) const;
	/** Body parameters with both vector levels and the rotation level as given. */
	static UE::NetPhysics::Tests::FNetPhysBodyParams MakeBodyParams(const FVector& Location, EVectorQuantization VectorLevel, ERotatorQuantization RotationLevel);
	/** True when Value times Scale is a whole number within the thousandth the engine's own grid check allows. */
	static bool IsOnGrid(double Value, double Scale);
	static bool IsOnGrid(const FVector& Value, double Scale);
	/** Counts the body's rows in one world from a server frame on that are off the grid of LocationScale and VelocityScale steps per unit and, with bShortRotation, off the 16 bit grid of the rotation's angles. */
	FGridCount CountOffGrid(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, double LocationScale, double VelocityScale, bool bShortRotation) const;
	/** The largest distance of the body on the owner from the server's at the same server frame over the last frames both recorded; a huge value without a common frame. */
	double MeasureOwnerErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body) const;

	/** QNT-01: the script of RSM-01 (a drop, a rest, a push) with bodies at the two decimals level. */
	void RunNothingDiverging(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bQuantization);
	/** QNT-02: one drifting, turning body per level. */
	void RunLevels(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** QNT-03a: a body that falls asleep, is woken on the server and falls asleep again. */
	void RunSleeping(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** QNT-03b: a body teleported on the server to places off the grid. */
	void RunTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	/** Steps per unit of the two levels the feature snaps to: the scales of the replicated movement on the wire. */
	static constexpr double TwoDecimalsScale = 128.0;
	static constexpr double OneDecimalScale = 8.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowQuantizationSpec)

void FNetPhysFlowQuantizationSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("QNT-01 On, nothing diverging"), [this, Context]()
		{
			RunNothingDiverging(Context, /*bQuantization*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("QNT-01"), { TEXT("QNT-01.1"), TEXT("QNT-01.2") }, [this, Context]()
		{
			RunNothingDiverging(Context, /*bQuantization*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("QNT-02 Each quantization level"), [this, Context]()
		{
			RunLevels(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("QNT-03a With sleeping"), [this, Context]()
		{
			RunSleeping(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("QNT-03b With teleport"), [this, Context]()
		{
			RunTeleport(Context);
		}, ENetPhysHostCapability::Body);
	});
}

UE::NetPhysics::Tests::FNetPhysFixtureOptions FNetPhysFlowQuantizationSpec::MakeQuantizationOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bQuantization) const
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Quantization.Enabled"), bQuantization ? TEXT("1") : TEXT("0") });
	return Options;
}

UE::NetPhysics::Tests::FNetPhysBodyParams FNetPhysFlowQuantizationSpec::MakeBodyParams(const FVector& Location, EVectorQuantization VectorLevel, ERotatorQuantization RotationLevel)
{
	UE::NetPhysics::Tests::FNetPhysBodyParams Params;
	Params.Location = Location;
	Params.LocationQuantization = VectorLevel;
	Params.VelocityQuantization = VectorLevel;
	Params.RotationQuantization = RotationLevel;
	return Params;
}

bool FNetPhysFlowQuantizationSpec::IsOnGrid(double Value, double Scale)
{
	const double Scaled = Value * Scale;
	return FMath::Abs(Scaled - FMath::RoundToDouble(Scaled)) <= 1.0e-3;
}

bool FNetPhysFlowQuantizationSpec::IsOnGrid(const FVector& Value, double Scale)
{
	return IsOnGrid(Value.X, Scale) && IsOnGrid(Value.Y, Scale) && IsOnGrid(Value.Z, Scale);
}

FNetPhysFlowQuantizationSpec::FGridCount FNetPhysFlowQuantizationSpec::CountOffGrid(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, double LocationScale, double VelocityScale, bool bShortRotation) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(WorldIndex, Body.Index);
	/** One step of an angle sent as 16 bits, in degrees; the hundredth of a step is what the engine's own check allows. */
	const double RotationStepDegrees = 360.0 / 65536.0;
	FGridCount Count;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= LatestServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (!Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, Row))
		{
			continue;
		}
		++Count.NumRows;
		Count.NumSleeping += Row.bSleeping ? 1 : 0;
		Count.NumOffLocation += IsOnGrid(Row.Position, LocationScale) ? 0 : 1;
		Count.NumOffLinearVelocity += IsOnGrid(Row.LinearVelocity, VelocityScale) ? 0 : 1;
		Count.NumOffAngularVelocity += IsOnGrid(FMath::RadiansToDegrees(Row.AngularVelocity), VelocityScale) ? 0 : 1;
		if (bShortRotation)
		{
			const FRotator Angles = Row.Rotation.Rotator();
			const bool bOnGrid = FMath::Abs(Angles.Pitch / RotationStepDegrees - FMath::RoundToDouble(Angles.Pitch / RotationStepDegrees)) <= 1.0e-2
				&& FMath::Abs(Angles.Yaw / RotationStepDegrees - FMath::RoundToDouble(Angles.Yaw / RotationStepDegrees)) <= 1.0e-2
				&& FMath::Abs(Angles.Roll / RotationStepDegrees - FMath::RoundToDouble(Angles.Roll / RotationStepDegrees)) <= 1.0e-2;
			Count.NumOffRotation += bOnGrid ? 0 : 1;
		}
	}
	return Count;
}

double FNetPhysFlowQuantizationSpec::MeasureOwnerErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(OwnerClient), FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - 4, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	return NumFramesCompared > 0 ? ErrorCm : TNumericLimits<double>::Max();
}

void FNetPhysFlowQuantizationSpec::RunNothingDiverging(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bQuantization)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeQuantizationOptions(Context, bQuantization)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	/** A body hung at 300 cm until the script drops it, one at rest, and one at rest until the script pushes it: the bodies of RSM-01, at the two decimals level. */
	FNetPhysBodyParams FallingParams = MakeBodyParams(FVector(0.0, 0.0, 300.0 + Host.GetBodyHalfHeight()), EVectorQuantization::RoundTwoDecimals, ERotatorQuantization::ShortComponents);
	FallingParams.bEnableGravity = false;
	const FNetPhysBodyId FallingBody = Host.SpawnBody(FallingParams);
	const FNetPhysBodyId RestingBody = Host.SpawnBody(MakeBodyParams(FVector(0.0, 400.0, Host.GetBodyHalfHeight() + 1.0), EVectorQuantization::RoundTwoDecimals, ERotatorQuantization::ShortComponents));
	const FNetPhysBodyId PushedBody = Host.SpawnBody(MakeBodyParams(FVector(0.0, 800.0, Host.GetBodyHalfHeight() + 1.0), EVectorQuantization::RoundTwoDecimals, ERotatorQuantization::ShortComponents));

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);

	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30;
	FNetPhysScriptedForce Drop;
	Drop.BodyIndex = FallingBody.Index;
	Drop.Acceleration = FVector(0.0, 0.0, -980.0);
	Drop.StartServerFrame = ScriptStartFrame;
	Recorder.AddScriptedForce(Drop);
	FNetPhysScriptedForce Push;
	Push.BodyIndex = PushedBody.Index;
	Push.Acceleration = FVector(1000.0, 0.0, 0.0);
	Push.StartServerFrame = ScriptStartFrame;
	Push.EndServerFrame = ScriptStartFrame + 60;
	Recorder.AddScriptedForce(Push);

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
	Fixture.TickPhysicsFrames(900);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsBefore;
	LogValue(TEXT("ResimsBeforeScript"), NumResimsBefore);
	LogValue(TEXT("Resims"), NumResims);

	FNetPhysStateRow FallenRow;
	FNetPhysStateRow PushedRow;
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, FallingBody.Index);
	const bool bFell = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, FallingBody.Index, LatestServerFrame, ENetPhysPass::Last, FallenRow) && FallenRow.Position.Z < 2.0 * Host.GetBodyHalfHeight();
	const bool bSlid = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, PushedBody.Index, LatestServerFrame, ENetPhysPass::Last, PushedRow) && PushedRow.Position.X > 100.0;
	Check(TEXT("QNT-01.Script"), bFell && bSlid, FString::Printf(TEXT("on the server the script dropped one body to the floor (z %.1f) and slid another along it (x %.1f)"), FallenRow.Position.Z, PushedRow.Position.X));

	const FNetPhysBodyId Bodies[] = { FallingBody, RestingBody, PushedBody };
	const TCHAR* BodyNames[] = { TEXT("dropped"), TEXT("resting"), TEXT("pushed") };
	const TCHAR* WorldNames[] = { TEXT("server"), TEXT("owner"), TEXT("observer") };
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds() && WorldIndex < UE_ARRAY_COUNT(WorldNames); ++WorldIndex)
	{
		for (int32 BodyIndex = 0; BodyIndex < UE_ARRAY_COUNT(Bodies); ++BodyIndex)
		{
			const FGridCount Count = CountOffGrid(WorldIndex, Bodies[BodyIndex], ScriptStartFrame, TwoDecimalsScale, TwoDecimalsScale, /*bShortRotation*/ true);
			LogValue(*FString::Printf(TEXT("RowsOffGrid.%s.%s"), WorldNames[WorldIndex], BodyNames[BodyIndex]), Count.GetNumOff());
			Check(WorldIndex == FNetPhysFixture::ServerWorldIndex ? TEXT("QNT-01.1") : TEXT("QNT-01.2"), Count.NumRows >= 850 && Count.GetNumOff() == 0,
				FString::Printf(TEXT("the %s body on the %s, %d steps: %d start off the 1/128 grid in location, %d in linear velocity, %d in angular velocity, %d off the 16 bit grid in rotation; none expected"),
					BodyNames[BodyIndex], WorldNames[WorldIndex], Count.NumRows, Count.NumOffLocation, Count.NumOffLinearVelocity, Count.NumOffAngularVelocity, Count.NumOffRotation));
		}
	}
	Check(TEXT("QNT-01.3"), NumResims == 0, FString::Printf(TEXT("owner and observer resimulated %d times in 30 s with nothing diverging, exactly none expected"), NumResims));

	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
}

void FNetPhysFlowQuantizationSpec::RunLevels(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeQuantizationOptions(Context, /*bQuantization*/ true)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	const EVectorQuantization VectorLevels[] = { EVectorQuantization::RoundTwoDecimals, EVectorQuantization::RoundOneDecimal, EVectorQuantization::RoundWholeNumber };
	const ERotatorQuantization RotationLevels[] = { ERotatorQuantization::ShortComponents, ERotatorQuantization::ByteComponents, ERotatorQuantization::ByteComponents };
	const double Scales[] = { TwoDecimalsScale, OneDecimalScale, 1.0 };
	const TCHAR* LevelNames[] = { TEXT("TwoDecimals"), TEXT("OneDecimal"), TEXT("Default") };
	constexpr int32 DefaultIndex = 2;
	FNetPhysBodyId Bodies[UE_ARRAY_COUNT(VectorLevels)];
	for (int32 LevelIndex = 0; LevelIndex < UE_ARRAY_COUNT(VectorLevels); ++LevelIndex)
	{
		/** No gravity or damping: the body drifts and turns under the scripted push and its own spin, through values off every grid. */
		FNetPhysBodyParams Params = MakeBodyParams(FVector(0.0, 600.0 * LevelIndex, 300.0), VectorLevels[LevelIndex], RotationLevels[LevelIndex]);
		Params.bEnableGravity = false;
		Params.LinearDamping = 0.0f;
		Params.AngularVelocity = FVector(10.0, 20.0, 30.0);
		Bodies[LevelIndex] = Host.SpawnBody(Params);
	}
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);

	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30;
	for (int32 LevelIndex = 0; LevelIndex < UE_ARRAY_COUNT(VectorLevels); ++LevelIndex)
	{
		FNetPhysScriptedForce Push;
		Push.BodyIndex = Bodies[LevelIndex].Index;
		Push.Acceleration = FVector(37.3, 11.7, 5.1);
		Push.StartServerFrame = ScriptStartFrame;
		Push.EndServerFrame = ScriptStartFrame + 60;
		Recorder.AddScriptedForce(Push);
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.TickPhysicsFrames(150);
	LogValue(TEXT("OwnerResimsBeforeScript"), NumOwnerResimsBefore);
	LogValue(TEXT("OwnerResims"), Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore);

	const TCHAR* WorldNames[] = { TEXT("server"), TEXT("owner") };
	for (int32 WorldIndex = 0; WorldIndex < UE_ARRAY_COUNT(WorldNames); ++WorldIndex)
	{
		for (int32 LevelIndex = 0; LevelIndex < UE_ARRAY_COUNT(VectorLevels); ++LevelIndex)
		{
			const bool bShortRotation = RotationLevels[LevelIndex] == ERotatorQuantization::ShortComponents;
			const FGridCount Count = CountOffGrid(WorldIndex, Bodies[LevelIndex], ScriptStartFrame, Scales[LevelIndex], Scales[LevelIndex], bShortRotation);
			LogValue(*FString::Printf(TEXT("RowsOffGrid.%s.%s"), WorldNames[WorldIndex], LevelNames[LevelIndex]), Count.GetNumOff());
			if (LevelIndex != DefaultIndex)
			{
				Check(TEXT("QNT-02.1"), Count.NumRows >= 100 && Count.GetNumOff() == 0,
					FString::Printf(TEXT("the %s body on the %s, %d steps: %d start off the 1/%.0f grid in location, %d in linear velocity, %d in angular velocity, %d off the 16 bit grid in rotation; none expected"),
						LevelNames[LevelIndex], WorldNames[WorldIndex], Count.NumRows, Count.NumOffLocation, Scales[LevelIndex], Count.NumOffLinearVelocity, Count.NumOffAngularVelocity, Count.NumOffRotation));
			}
			else
			{
				/** Characterization: the engine-default levels are skipped, so the body is not snapped to the whole numbers its replicated movement is sent as. */
				Check(TEXT("QNT-02.2"), Count.NumRows >= 100 && Count.NumOffLocation > Count.NumRows / 2 && Count.NumOffLinearVelocity > Count.NumRows / 2,
					FString::Printf(TEXT("the body at the engine-default levels on the %s, %d steps: %d start off the whole-number grid in location and %d in linear velocity, pinned at more than half: the default levels are not snapped"),
						WorldNames[WorldIndex], Count.NumRows, Count.NumOffLocation, Count.NumOffLinearVelocity));
			}
		}
	}

	/** Characterization: the byte level of the rotation is skipped too, so the one decimal body's rotation is on no 16 bit grid. */
	const FGridCount ByteRotationCount = CountOffGrid(FNetPhysFixture::ServerWorldIndex, Bodies[1], ScriptStartFrame, OneDecimalScale, OneDecimalScale, /*bShortRotation*/ true);
	Check(TEXT("QNT-02.3"), ByteRotationCount.NumOffRotation > ByteRotationCount.NumRows / 2,
		FString::Printf(TEXT("the body whose rotation level is the engine default on the server: %d of %d steps start off the 16 bit rotation grid, pinned at more than half"), ByteRotationCount.NumOffRotation, ByteRotationCount.NumRows));

	for (int32 LevelIndex = 0; LevelIndex < UE_ARRAY_COUNT(VectorLevels); ++LevelIndex)
	{
		const double ErrorCm = MeasureOwnerErrorNow(Bodies[LevelIndex]);
		LogValue(*FString::Printf(TEXT("OwnerErrorCm.%s"), LevelNames[LevelIndex]), ErrorCm);
		Check(TEXT("QNT-02.4"), ErrorCm <= ToleranceCm, FString::Printf(TEXT("the %s body on the owner is %.3f cm from the server's at the same server frame; tolerance %.1f cm"), LevelNames[LevelIndex], ErrorCm, ToleranceCm));
	}

	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
}

void FNetPhysFlowQuantizationSpec::RunSleeping(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	/** A grid drift is logged as an error, which fails the case: no check of its own. */
	if (!Fixture.SetUp(*this, MakeQuantizationOptions(Context, /*bQuantization*/ true)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams Params = MakeBodyParams(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 20.0), EVectorQuantization::RoundTwoDecimals, ERotatorQuantization::ShortComponents);
	Params.bAllowSleep = true;
	const FNetPhysBodyId Body = Host.SpawnBody(Params);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	Fixture.TickPhysicsFrames(150);

	FNetPhysStateRow ServerRow;
	FNetPhysStateRow OwnerRow;
	const int32 FrameBeforeWake = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	const bool bAsleepBeforeWake = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, FrameBeforeWake, ENetPhysPass::Last, ServerRow) && ServerRow.bSleeping
		&& Recorder.FindState(OwnerWorld, Body.Index, FrameBeforeWake, ENetPhysPass::Last, OwnerRow) && OwnerRow.bSleeping;
	Check(TEXT("QNT-03a.1"), bAsleepBeforeWake, FString::Printf(TEXT("the body is asleep on the server (%d) and on the owner (%d) 150 frames after it came to rest"), ServerRow.bSleeping ? 1 : 0, OwnerRow.bSleeping ? 1 : 0));

	/** Woken by a hop on the server: the clients learn of it through the replicated movement. */
	Host.AddBodyImpulse(Body, FNetPhysFixture::ServerWorldIndex, FVector(0.0, 0.0, 300.0));
	Fixture.TickPhysicsFrames(30);
	const int32 FrameInHop = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	const bool bAwakeInHop = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, FrameInHop - 15, ENetPhysPass::Last, ServerRow) && !ServerRow.bSleeping && ServerRow.Position.Z > Host.GetBodyHalfHeight() + 5.0;
	Check(TEXT("QNT-03a.2"), bAwakeInHop, FString::Printf(TEXT("the body is awake and off the floor on the server half a second after the impulse (asleep %d, z %.2f)"), ServerRow.bSleeping ? 1 : 0, ServerRow.Position.Z));
	Fixture.TickPhysicsFrames(180);

	const FGridCount ServerCount = CountOffGrid(FNetPhysFixture::ServerWorldIndex, Body, StartFrame, TwoDecimalsScale, TwoDecimalsScale, /*bShortRotation*/ true);
	const FGridCount OwnerCount = CountOffGrid(OwnerWorld, Body, StartFrame, TwoDecimalsScale, TwoDecimalsScale, /*bShortRotation*/ true);
	LogValue(TEXT("ServerRowsAsleep"), ServerCount.NumSleeping);
	LogValue(TEXT("OwnerRowsAsleep"), OwnerCount.NumSleeping);
	LogValue(TEXT("OwnerResims"), Recorder.NumResims(OwnerWorld));
	Check(TEXT("QNT-03a.3"), ServerCount.NumRows >= 300 && ServerCount.GetNumOff() == 0 && OwnerCount.NumRows >= 300 && OwnerCount.GetNumOff() == 0,
		FString::Printf(TEXT("through sleep, wake and sleep the body starts %d of %d steps off its grids on the server and %d of %d on the owner, none expected"), ServerCount.GetNumOff(), ServerCount.NumRows, OwnerCount.GetNumOff(), OwnerCount.NumRows));

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	const bool bAsleepAtEnd = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame, ENetPhysPass::Last, ServerRow) && ServerRow.bSleeping
		&& Recorder.FindState(OwnerWorld, Body.Index, LatestServerFrame, ENetPhysPass::Last, OwnerRow) && OwnerRow.bSleeping;
	const double ErrorCm = MeasureOwnerErrorNow(Body);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("QNT-03a.4"), bAsleepAtEnd && ErrorCm <= ToleranceCm, FString::Printf(TEXT("at the end the body is asleep on the server (%d) and on the owner (%d), %.3f cm apart at the same server frame; tolerance %.1f cm"), ServerRow.bSleeping ? 1 : 0, OwnerRow.bSleeping ? 1 : 0, ErrorCm, ToleranceCm));

	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysFlowQuantizationSpec::RunTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	/** A grid drift is logged as an error, which fails the case: no check of its own. */
	if (!Fixture.SetUp(*this, MakeQuantizationOptions(Context, /*bQuantization*/ true)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Body = Host.SpawnBody(MakeBodyParams(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), EVectorQuantization::RoundTwoDecimals, ERotatorQuantization::ShortComponents));
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	/** Places and a rotation off every grid, one by each way a body is moved on the server. */
	const ENetPhysTeleport Teleports[] = { ENetPhysTeleport::TeleportPhysics, ENetPhysTeleport::ResetPhysics, ENetPhysTeleport::Unflagged };
	const FVector Places[] = { FVector(333.3371, 111.1193, 0.1237), FVector(-207.7713, 419.4447, 0.2719), FVector(51.0031, -388.6659, 0.3331) };
	const FQuat Turn = FRotator(0.0, 12.3457, 0.0).Quaternion();
	const int32 NumTeleports = UE_ARRAY_COUNT(Teleports);
	int32 NumTeleportsLanded = 0;
	for (int32 TeleportIndex = 0; TeleportIndex < NumTeleports; ++TeleportIndex)
	{
		const FVector Place = Places[TeleportIndex] + FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
		Host.TeleportBody(Body, Place, Turn, Teleports[TeleportIndex]);
		Fixture.TickPhysicsFrames(60);
		FNetPhysStateRow ServerRow;
		const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
		const bool bLanded = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame, ENetPhysPass::Last, ServerRow) && FVector::Dist2D(ServerRow.Position, Place) <= 5.0;
		NumTeleportsLanded += bLanded ? 1 : 0;
		const double ErrorCm = MeasureOwnerErrorNow(Body);
		LogValue(*FString::Printf(TEXT("OwnerErrorCm.Teleport%d"), TeleportIndex), ErrorCm);
		Check(TEXT("QNT-03b.2"), ErrorCm <= ToleranceCm, FString::Printf(TEXT("60 frames after teleport %d the body on the owner is %.3f cm from the server's at the same server frame; tolerance %.1f cm"), TeleportIndex, ErrorCm, ToleranceCm));
	}
	Check(TEXT("QNT-03b.1"), NumTeleportsLanded == NumTeleports, FString::Printf(TEXT("%d of the %d teleports left the body within 5 cm of the place it was sent to on the server"), NumTeleportsLanded, NumTeleports));

	/** The game thread writes the teleported pose between two steps, so the step after each teleport starts off the grid on the server and is snapped when it ends. */
	const FGridCount ServerCount = CountOffGrid(FNetPhysFixture::ServerWorldIndex, Body, StartFrame, TwoDecimalsScale, TwoDecimalsScale, /*bShortRotation*/ true);
	const FGridCount OwnerCount = CountOffGrid(OwnerWorld, Body, StartFrame, TwoDecimalsScale, TwoDecimalsScale, /*bShortRotation*/ true);
	LogValue(TEXT("ServerRowsOffGrid"), ServerCount.GetNumOff());
	LogValue(TEXT("ServerRowsOffGridLocation"), ServerCount.NumOffLocation);
	LogValue(TEXT("ServerRowsOffGridRotation"), ServerCount.NumOffRotation);
	LogValue(TEXT("OwnerRowsOffGrid"), OwnerCount.GetNumOff());
	LogValue(TEXT("OwnerResims"), Recorder.NumResims(OwnerWorld));
	Check(TEXT("QNT-03b.3"), ServerCount.NumRows >= 180 && ServerCount.NumOffLocation <= NumTeleports && ServerCount.NumOffRotation <= NumTeleports && ServerCount.NumOffLinearVelocity == 0 && ServerCount.NumOffAngularVelocity == 0,
		FString::Printf(TEXT("on the server the body starts %d of %d steps off the grid in location and %d in rotation, expected no more than the %d steps that follow a teleport; %d in linear and %d in angular velocity, none expected"),
			ServerCount.NumOffLocation, ServerCount.NumRows, ServerCount.NumOffRotation, NumTeleports, ServerCount.NumOffLinearVelocity, ServerCount.NumOffAngularVelocity));
	Check(TEXT("QNT-03b.4"), OwnerCount.NumRows >= 180 && OwnerCount.GetNumOff() == 0,
		FString::Printf(TEXT("on the owner the body starts %d of %d steps off its grids (%d location, %d linear velocity, %d angular velocity, %d rotation), none expected: the owner takes the teleport from a state that is on the grid"),
			OwnerCount.GetNumOff(), OwnerCount.NumRows, OwnerCount.NumOffLocation, OwnerCount.NumOffLinearVelocity, OwnerCount.NumOffAngularVelocity, OwnerCount.NumOffRotation));

	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
