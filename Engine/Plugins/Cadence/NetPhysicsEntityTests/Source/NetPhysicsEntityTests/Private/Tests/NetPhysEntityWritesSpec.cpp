// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HasUEPhysicsProperties.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "NetPhysEntityCases.h"
#include "NetPhysEntityHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"
#include "Templates/SharedPointer.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private
{
	/** What a bound physics transform override was handed. */
	struct FEntityTransformOverrideCalls
	{
		int32 NumCalls = 0;
		FVector LastTranslation = FVector::ZeroVector;
	};
}

/** Entity: game code's writes to an entity body: through has_dynamics on one machine or on two, and through the physics properties inside a resimulated window. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityWritesSpec, "Entity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets up one body drifting at 30 cm/s along Y; invalid when the set-up failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SetUpDriftingBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, float FrameSeconds = 0.0f);
	/** Runs Write for the owner now and for the server on the frame it reaches the owner's server frame, as predicted game code does. False when the server never got there. */
	bool WriteOnOwnerAndServer(TFunctionRef<void(int32)> Write);

	void RunPredictedWrite(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysEntityHost::EDynamicsWrite Kind, const FVector& Value);
	void RunClientOnlyWrite(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunForceForOneFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, float StepsPerFrame);
	void RunVelocityLimit(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bOnEveryMachine);
	void RunPropertiesWriteInResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 WriteIndex);
	void RunPhysicsTransformOverride(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunTransformWriteOnOwnerAndServer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr double ToleranceCm = 2.0;
	static constexpr double VelocityTolerance = 1.0;
	/** Frames judged after a write: enough for the server's state to reach a client and be applied. */
	static constexpr int32 NumFramesJudged = 30;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityWritesSpec)

void FNetPhysEntityWritesSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ENT-13a An impulse on the owner and the server, the observer left out"), [this, Context]()
		{
			RunPredictedWrite(Context, TEXT("ENT-13a"), FNetPhysEntityHost::EDynamicsWrite::LinearImpulse, FVector(10000.0, 0.0, 0.0));
		});

		Case(TEXT("ENT-13b A velocity set on the owner and the server, the observer left out"), [this, Context]()
		{
			RunPredictedWrite(Context, TEXT("ENT-13b"), FNetPhysEntityHost::EDynamicsWrite::LinearVelocity, FVector(100.0, 30.0, 0.0));
		});

		Case(TEXT("ENT-13c An impulse on the owner only"), [this, Context]()
		{
			RunClientOnlyWrite(Context);
		});

		Case(TEXT("ENT-13d A force for a game frame of one solver step"), [this, Context]()
		{
			RunForceForOneFrame(Context, TEXT("ENT-13d"), 1.0f);
		});

		Case(TEXT("ENT-13e A force for a game frame of two solver steps"), [this, Context]()
		{
			RunForceForOneFrame(Context, TEXT("ENT-13e"), 2.0f);
		});

		Case(TEXT("ENT-13f A force for a game frame with no solver step"), [this, Context]()
		{
			RunForceForOneFrame(Context, TEXT("ENT-13f"), 0.5f);
		});

		Case(TEXT("ENT-13g A velocity limit set on the server only"), [this, Context]()
		{
			RunVelocityLimit(Context, TEXT("ENT-13g"), /*bOnEveryMachine*/ false);
		});

		Case(TEXT("ENT-13h A velocity limit set on every machine"), [this, Context]()
		{
			RunVelocityLimit(Context, TEXT("ENT-13h"), /*bOnEveryMachine*/ true);
		});

		Case(TEXT("ENT-14a A linear velocity write of the physics properties inside a resimulated window"), [this, Context]()
		{
			RunPropertiesWriteInResim(Context, TEXT("ENT-14a"), 0);
		});

		Case(TEXT("ENT-14b An angular velocity write of the physics properties inside a resimulated window"), [this, Context]()
		{
			RunPropertiesWriteInResim(Context, TEXT("ENT-14b"), 1);
		});

		Case(TEXT("ENT-14c A gravity write of the physics properties inside a resimulated window"), [this, Context]()
		{
			RunPropertiesWriteInResim(Context, TEXT("ENT-14c"), 2);
		});

		Case(TEXT("ENT-14d A physics transform write of the physics properties inside a resimulated window"), [this, Context]()
		{
			RunPropertiesWriteInResim(Context, TEXT("ENT-14d"), 3);
		});

		Case(TEXT("ENT-14e A physics transform write with the override delegate bound"), [this, Context]()
		{
			RunPhysicsTransformOverride(Context);
		});

		Case(TEXT("ENT-34 A global transform write on the owning client and the server on the same server frame"), [this, Context]()
		{
			RunTransformWriteOnOwnerAndServer(Context);
		});
	});
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysEntityWritesSpec::SetUpDriftingBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, float FrameSeconds)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.FrameSeconds = FrameSeconds;
	if (!SetUpOnEntityHost(Fixture, *this, Options))
	{
		return FNetPhysBodyId();
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0)));
	if (!TickUntilReady(Fixture, 45))
	{
		return FNetPhysBodyId();
	}
	return Body;
}

bool FNetPhysEntityWritesSpec::WriteOnOwnerAndServer(TFunctionRef<void(int32)> Write)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const int32 WriteServerFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Write(OwnerWorld);
	const bool bReached = Fixture.GetUpcomingServerFrame(ServerWorld) == WriteServerFrame || Fixture.TickUntil([this, WriteServerFrame]() { return Fixture.GetUpcomingServerFrame(UE::NetPhysics::Tests::EntityCases::ServerWorld) >= WriteServerFrame; }, 60);
	if (!bReached || Fixture.GetUpcomingServerFrame(ServerWorld) != WriteServerFrame)
	{
		return false;
	}
	Write(ServerWorld);
	return true;
}

void FNetPhysEntityWritesSpec::RunPredictedWrite(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysEntityHost::EDynamicsWrite Kind, const FVector& Value)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context);
	if (!Body.IsValid())
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	FNetPhysStateRow ServerBefore;
	GetLatestState(Fixture, ServerWorld, Body, ServerBefore);
	const bool bWritten = WriteOnOwnerAndServer([this, Body, Kind, Value](int32 WorldIndex)
	{
		GetEntityHost(Fixture).WriteBodyDynamics(Body, WorldIndex, Kind, Value);
	});
	Fixture.TickPhysicsFrames(NumFramesJudged);
	FNetPhysStateRow ServerAfter;
	const bool bHasRows = GetLatestState(Fixture, ServerWorld, Body, ServerAfter);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore[0];
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumResimsBefore[1];
	const double OwnerErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	const double ObserverErrorCm = MeasureErrorNow(Fixture, Body, ObserverWorld);
	LogValue(TEXT("ServerSpeedChange"), FVector::Dist(ServerAfter.LinearVelocity, ServerBefore.LinearVelocity));
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	if (!Check(*FString::Printf(TEXT("%s.0"), Id), bWritten && bHasRows && FVector::Dist(ServerAfter.LinearVelocity, ServerBefore.LinearVelocity) > 50.0, FString::Printf(TEXT("the write was issued on the owner and, on the same server frame, on the server: %d, and changed the server body's velocity by %.1f cm/s"), bWritten ? 1 : 0, FVector::Dist(ServerAfter.LinearVelocity, ServerBefore.LinearVelocity))))
	{
		return;
	}
	Check(*FString::Printf(TEXT("%s.1"), Id), NumOwnerResims == 0 && OwnerErrorCm <= ToleranceCm, FString::Printf(TEXT("the owner, which made the write itself on the same server frame, resimulated %d times (none expected) and is %.3f cm from the server's; tolerance %.1f cm"), NumOwnerResims, OwnerErrorCm, ToleranceCm));
	Check(*FString::Printf(TEXT("%s.2"), Id), NumObserverResims == 1 && ObserverErrorCm <= ToleranceCm, FString::Printf(TEXT("the observer, which did not make the write, resimulated %d times (one correction expected) and is %.3f cm from the server's; tolerance %.1f cm"), NumObserverResims, ObserverErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysEntityWritesSpec::RunClientOnlyWrite(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context);
	if (!Body.IsValid())
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	GetEntityHost(Fixture).WriteBodyDynamics(Body, OwnerWorld, FNetPhysEntityHost::EDynamicsWrite::LinearImpulse, FVector(10000.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(NumFramesJudged);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore[0];
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumResimsBefore[1];
	const double OwnerErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	const double OwnerVelocityError = MeasureVelocityErrorNow(Fixture, Body, OwnerWorld);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("OwnerVelocityError"), OwnerVelocityError);
	Check(TEXT("ENT-13c.1"), NumOwnerResims == 1 && OwnerErrorCm <= ToleranceCm && OwnerVelocityError <= VelocityTolerance && NumObserverResims == 0,
		FString::Printf(TEXT("an impulse the owner alone applied was taken back with %d resimulations (one correction expected), leaving its body %.3f cm and %.3f cm/s from the server's (tolerances %.1f cm, %.1f cm/s); the observer resimulated %d times (none expected)"), NumOwnerResims, OwnerErrorCm, OwnerVelocityError, ToleranceCm, VelocityTolerance, NumObserverResims));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysEntityWritesSpec::RunForceForOneFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, float StepsPerFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const float StepSeconds = 1.0f / 30.0f;
	const FNetPhysBodyId Body = SetUpDriftingBody(Context, StepSeconds * StepsPerFrame);
	if (!Body.IsValid())
	{
		return;
	}
	const UWorld* Server = Fixture.GetServerWorld();
	if (StepsPerFrame < 1.0f)
	{
		/** Frames with and without a solver step alternate: go on until the frame just ticked had one, so the next has none. */
		int32 SolverFrame = FNetPhysFixture::GetSolverFrame(Server);
		for (int32 Frame = 0; Frame < 4; ++Frame)
		{
			Fixture.TickFrames(1);
			const bool bStepped = FNetPhysFixture::GetSolverFrame(Server) != SolverFrame;
			SolverFrame = FNetPhysFixture::GetSolverFrame(Server);
			if (bStepped)
			{
				break;
			}
		}
	}
	FNetPhysStateRow ServerBefore;
	GetLatestState(Fixture, ServerWorld, Body, ServerBefore);
	const int32 SolverFrameBefore = FNetPhysFixture::GetSolverFrame(Server);
	/** 300 cm/s^2 on the 100 kg body, asked for once: game code applies a force for the frame it runs in. */
	const double AccelerationCm = 300.0;
	GetEntityHost(Fixture).WriteBodyDynamics(Body, ServerWorld, FNetPhysEntityHost::EDynamicsWrite::Force, FVector(AccelerationCm * 100.0, 0.0, 0.0));
	Fixture.TickFrames(1);
	const int32 NumStepsInFrame = FNetPhysFixture::GetSolverFrame(Server) - SolverFrameBefore;
	Fixture.TickFrames(6);
	FNetPhysStateRow ServerAfter;
	const bool bHasRows = GetLatestState(Fixture, ServerWorld, Body, ServerAfter);
	const double SpeedGained = ServerAfter.LinearVelocity.X - ServerBefore.LinearVelocity.X;
	const double SpeedExpected = AccelerationCm * StepSeconds * StepsPerFrame;
	LogValue(TEXT("SolverStepsInTheFrame"), NumStepsInFrame);
	LogValue(TEXT("SpeedGained"), SpeedGained);
	LogValue(TEXT("SpeedExpected"), SpeedExpected);
	Check(*FString::Printf(TEXT("%s.1"), Id), bHasRows && FMath::Abs(SpeedGained - SpeedExpected) <= 0.5, FString::Printf(TEXT("a force of 300 cm/s^2 applied for one game frame of %.4f s, which ran %d solver steps, gave the server's body %.3f cm/s; %.3f cm/s expected: the force is delivered for the game frame"), StepSeconds * StepsPerFrame, NumStepsInFrame, SpeedGained, SpeedExpected));
	RecorderHash.Add(NumStepsInFrame);
	RecorderHash.Add(static_cast<int32>(FMath::RoundToInt(SpeedGained * 100.0)));
}

void FNetPhysEntityWritesSpec::RunVelocityLimit(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bOnEveryMachine)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context);
	if (!Body.IsValid())
	{
		return;
	}
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const double LimitCm = 60.0;
	for (int32 WorldIndex = 0; WorldIndex < (bOnEveryMachine ? Fixture.NumWorlds() : 1); ++WorldIndex)
	{
		GetEntityHost(Fixture).WriteBodyDynamics(Body, WorldIndex, FNetPhysEntityHost::EDynamicsWrite::MaxLinearVelocity, FVector(LimitCm, 0.0, 0.0));
	}
	Fixture.TickPhysicsFrames(20);
	/** A force every machine applies on the same steps pushes the body past the limit for a second. */
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	FNetPhysScriptedForce Force;
	Force.BodyIndex = Body.Index;
	Force.Acceleration = FVector(300.0, 0.0, 0.0);
	Force.StartServerFrame = BaseServerFrame + 20;
	Force.EndServerFrame = Force.StartServerFrame + 30;
	Recorder.AddScriptedForce(Force);
	const int32 NumResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	Fixture.TickPhysicsFrames(70);
	FNetPhysStateRow ServerAfter;
	const bool bHasRows = GetLatestState(Fixture, ServerWorld, Body, ServerAfter);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore[0];
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumResimsBefore[1];
	const double ErrorCm = FMath::Max(MeasureErrorNow(Fixture, Body, OwnerWorld), MeasureErrorNow(Fixture, Body, ObserverWorld));
	LogValue(TEXT("ServerSpeed"), ServerAfter.LinearVelocity.Size());
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("ClientErrorCm"), ErrorCm);
	if (!Check(*FString::Printf(TEXT("%s.0"), Id), bHasRows && ServerAfter.LinearVelocity.Size() <= LimitCm + VelocityTolerance && ServerAfter.LinearVelocity.Size() >= LimitCm - VelocityTolerance, FString::Printf(TEXT("pushed for a second, the server's body moves at %.2f cm/s; its limit of %.0f cm/s expected"), ServerAfter.LinearVelocity.Size(), LimitCm)))
	{
		return;
	}
	Check(*FString::Printf(TEXT("%s.1"), Id), NumOwnerResims == 0 && NumObserverResims == 0 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("while the body ran into its velocity limit the owner resimulated %d times and the observer %d times (none expected: every machine has the limit) and the client bodies ended at most %.3f cm from the server's; tolerance %.1f cm"), NumOwnerResims, NumObserverResims, ErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysEntityWritesSpec::RunPropertiesWriteInResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 WriteIndex)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context);
	if (!Body.IsValid())
	{
		return;
	}
	if (!Check(*FString::Printf(TEXT("%s.0"), Id), !verse::has_ue_physics_properties_impl::OnOverridePhysicsTransformWrite().IsBound(), TEXT("nothing is bound to the physics transform override of the process, so the write goes to the solver")))
	{
		return;
	}
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysStateRow OwnerBefore;
	GetLatestState(Fixture, OwnerWorld, Body, OwnerBefore);
	/** The owner writes on its own, as a predicting client does; the server's states of that frame are still 10 frames away. */
	const int32 WriteServerFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	switch (WriteIndex)
	{
	case 0:
		EntityHost.WriteBodyProperties(Body, OwnerWorld, FNetPhysEntityHost::EPropertiesWrite::LinearVelocity, FVector(200.0, 0.0, 0.0));
		break;
	case 1:
		EntityHost.WriteBodyProperties(Body, OwnerWorld, FNetPhysEntityHost::EPropertiesWrite::AngularVelocity, FVector(0.0, 0.0, 3.0));
		break;
	case 2:
		EntityHost.WriteBodyProperties(Body, OwnerWorld, FNetPhysEntityHost::EPropertiesWrite::GravityOn, FVector::ZeroVector);
		break;
	default:
		EntityHost.TeleportBodyBy(Body, OwnerWorld, FNetPhysEntityHost::ETeleportEntry::PhysicsTransform, OwnerBefore.Position + FVector(150.0, 0.0, 0.0), OwnerBefore.Rotation);
		break;
	}
	/** Three steps forward with the write in them, then a resimulation of the last five: the write's step is replayed. */
	Fixture.TickFrames(3);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.RequestResim(Body, OwnerClient, 5);
	Fixture.TickFrames(2);
	const int32 JudgedFrame = WriteServerFrame + 2;
	bool bWindowCoversWrite = false;
	for (int32 ResimIndex = NumResimsBefore; ResimIndex < Recorder.NumResims(OwnerWorld); ++ResimIndex)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, ResimIndex);
		bWindowCoversWrite |= Resim.StartServerFrame <= WriteServerFrame && Resim.StartServerFrame + Resim.NumSteps > JudgedFrame;
	}
	FNetPhysStateRow FirstRow;
	FNetPhysStateRow LastRow;
	const bool bHasRows = Recorder.FindState(OwnerWorld, Body.Index, JudgedFrame, ENetPhysPass::First, FirstRow) && Recorder.FindState(OwnerWorld, Body.Index, JudgedFrame, ENetPhysPass::Last, LastRow);
	const double WriteEffect = FVector::Dist(FirstRow.Position, OwnerBefore.Position + OwnerBefore.LinearVelocity * (3.0 / 30.0)) + FVector::Dist(FirstRow.LinearVelocity, OwnerBefore.LinearVelocity) + FVector::Dist(FirstRow.AngularVelocity, OwnerBefore.AngularVelocity);
	const double PassDifference = FVector::Dist(FirstRow.Position, LastRow.Position) + FVector::Dist(FirstRow.LinearVelocity, LastRow.LinearVelocity) + FVector::Dist(FirstRow.AngularVelocity, LastRow.AngularVelocity);
	LogValue(TEXT("WriteEffect"), WriteEffect);
	LogValue(TEXT("PassDifference"), PassDifference);
	LogValue(TEXT("ResimPassRow"), LastRow.Pass);
	if (!Check(*FString::Printf(TEXT("%s.1"), Id), bHasRows && bWindowCoversWrite && LastRow.Pass > 0 && WriteEffect > 1.0, FString::Printf(TEXT("the owner's forward pass shows the write two steps after it (it differs from the undisturbed drift by %.3f in cm, cm/s and rad/s summed), and a resimulation replayed the write's step: %d"), WriteEffect, (bWindowCoversWrite && LastRow.Pass > 0) ? 1 : 0)))
	{
		return;
	}
	Check(*FString::Printf(TEXT("%s.2"), Id), PassDifference <= 0.1, FString::Printf(TEXT("two steps after the write the resimulated pass differs from the forward pass by %.3f (cm, cm/s and rad/s summed); no difference expected: the write is applied on its frame in every pass"), PassDifference));
	RecorderHash.Add(static_cast<int32>(FMath::RoundToInt(PassDifference * 10.0)));
}

void FNetPhysEntityWritesSpec::RunPhysicsTransformOverride(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context);
	if (!Body.IsValid())
	{
		return;
	}
	verse::has_ue_physics_properties_impl::FOverridePhysicsTransformWrite& Override = verse::has_ue_physics_properties_impl::OnOverridePhysicsTransformWrite();
	if (!Check(TEXT("ENT-14e.0"), !Override.IsBound(), TEXT("nothing is bound to the physics transform override of the process before the case binds its own")))
	{
		return;
	}
	const TSharedRef<FEntityTransformOverrideCalls> Calls = MakeShared<FEntityTransformOverrideCalls>();
	Override.BindLambda([Calls](UWorld&, Chaos::FSingleParticlePhysicsProxy&, const FVector& Translation, const FQuat&)
	{
		++Calls->NumCalls;
		Calls->LastTranslation = Translation;
		return true;
	});
	ON_SCOPE_EXIT
	{
		verse::has_ue_physics_properties_impl::OnOverridePhysicsTransformWrite().Unbind();
	};
	FNetPhysStateRow ServerBefore;
	GetLatestState(Fixture, ServerWorld, Body, ServerBefore);
	const FVector Destination = ServerBefore.Position + FVector(150.0, 0.0, 0.0);
	GetEntityHost(Fixture).TeleportBodyBy(Body, ServerWorld, FNetPhysEntityHost::ETeleportEntry::PhysicsTransform, Destination, ServerBefore.Rotation);
	Fixture.TickPhysicsFrames(10);
	FNetPhysStateRow ServerAfter;
	const bool bHasRows = GetLatestState(Fixture, ServerWorld, Body, ServerAfter);
	const double MovedX = ServerAfter.Position.X - ServerBefore.Position.X;
	LogValue(TEXT("OverrideCalls"), Calls->NumCalls);
	LogValue(TEXT("ServerMovedXCm"), MovedX);
	Check(TEXT("ENT-14e.1"), bHasRows && Calls->NumCalls == 1 && Calls->LastTranslation.Equals(Destination, 0.01) && FMath::Abs(MovedX) <= 1.0,
		FString::Printf(TEXT("with the override bound and taking the write it was called %d times (once expected) with the destination of the write: %d, and the server's body moved %.2f cm along X; no move expected: the write goes where the delegate sends it"), Calls->NumCalls, Calls->LastTranslation.Equals(Destination, 0.01) ? 1 : 0, MovedX));
	RecorderHash.Add(Calls->NumCalls);
}

void FNetPhysEntityWritesSpec::RunTransformWriteOnOwnerAndServer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context);
	if (!Body.IsValid())
	{
		return;
	}
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 WriteServerFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 SeqBefore = EntityHost.GetMovementTeleportSeq(Body, ServerWorld);
	const int32 NumResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	/** The same destination on both machines, as a predicted handler computes it from the same state on the same frame: 150 cm beside the body's path. */
	const FVector Destination = EntityHost.GetBodyGlobalTransform(Body, OwnerWorld).GetLocation() + FVector(150.0, 0.0, 0.0);
	const bool bWritten = WriteOnOwnerAndServer([this, Body, Destination](int32 WorldIndex)
	{
		GetEntityHost(Fixture).TeleportBodyBy(Body, WorldIndex, FNetPhysEntityHost::ETeleportEntry::GlobalTransform, Destination, FQuat::Identity);
	});
	Fixture.TickPhysicsFrames(NumFramesJudged);
	const int32 SeqAdvance = EntityHost.GetMovementTeleportSeq(Body, ServerWorld) - SeqBefore;
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore[0];
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumResimsBefore[1];
	/** Frames after the write on which the owner, as it first simulated them, was not where the server was: a second teleport or a correction shows here. */
	int32 NumOwnerFramesOff = 0;
	int32 NumFramesCompared = 0;
	const int32 LastServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	for (int32 Frame = WriteServerFrame + 2; Frame <= LastServerFrame; ++Frame)
	{
		FNetPhysStateRow OwnerRow;
		FNetPhysStateRow ServerRow;
		if (Recorder.FindState(OwnerWorld, Body.Index, Frame, ENetPhysPass::First, OwnerRow) && Recorder.FindState(ServerWorld, Body.Index, Frame, ENetPhysPass::Last, ServerRow))
		{
			++NumFramesCompared;
			NumOwnerFramesOff += FVector::Dist(OwnerRow.Position, ServerRow.Position) > ToleranceCm ? 1 : 0;
		}
	}
	const double OwnerErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	const double ObserverErrorCm = MeasureErrorNow(Fixture, Body, ObserverWorld);
	LogValue(TEXT("ServerSeqAdvance"), SeqAdvance);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("OwnerFramesOff"), NumOwnerFramesOff);
	LogValue(TEXT("FramesCompared"), NumFramesCompared);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	if (!Check(TEXT("ENT-34.0"), bWritten && SeqAdvance == 1 && NumFramesCompared >= 10, FString::Printf(TEXT("the write was issued on the owner and, on the same server frame, on the server: %d; the server registered %d teleports (one expected)"), bWritten ? 1 : 0, SeqAdvance)))
	{
		return;
	}
	Check(TEXT("ENT-34.1"), NumOwnerResims <= 1 && NumOwnerFramesOff == 0 && OwnerErrorCm <= ToleranceCm, FString::Printf(TEXT("the owner, which teleported its body itself on the same server frame, resimulated %d times (at most one expected, no run of them), was more than %.1f cm from the server on %d of the %d frames after the write as it first simulated them (none expected: no second teleport), and ended %.3f cm from the server's"), NumOwnerResims, ToleranceCm, NumOwnerFramesOff, NumFramesCompared, OwnerErrorCm));
	Check(TEXT("ENT-34.2"), NumObserverResims <= 1 && ObserverErrorCm <= ToleranceCm, FString::Printf(TEXT("the observer resimulated %d times (at most the one that applies the teleport expected) and ended %.3f cm from the server's; tolerance %.1f cm"), NumObserverResims, ObserverErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
