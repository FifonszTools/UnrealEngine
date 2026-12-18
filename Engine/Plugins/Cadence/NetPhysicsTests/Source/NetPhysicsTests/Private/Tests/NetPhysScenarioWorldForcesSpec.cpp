// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysScenarioWorldStand.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::WorldStand
{
	/** What the server alone does to the bodies of a force stand. */
	enum class EForceStand : uint8
	{
		RadialForce,
		LinearForce,
		RadialImpulse,
		LinearImpulse,
		AngularImpulse,
		Torque,
		SetLinearVelocity,
		SetAngularVelocity,
	};
}

/** Scenario.World, forces: bodies the server alone pushes, spins, sets the velocity of, damps and moves, and the clients learn of through replication. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioWorldForcesSpec, "Scenario.World", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	NETPHYS_WORLD_STAND_SPEC_MEMBERS()

	using EForceStand = UE::NetPhysics::Tests::WorldStand::EForceStand;

	void PushBoxes(FWorldStand& Stand, EForceStand Kind);
	void DampBoxes(FWorldStand& Stand, bool bAngular);
	void MoveBox(FWorldStand& Stand);
	/** The fastest the server's body turned since the stand began, in degrees per second. */
	double MeasureServerPeakAngularSpeed(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame) const;

	/** How many frames in a row the server applies a force or a torque. */
	static constexpr int32 NumForceFrames = 15;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioWorldForcesSpec)

NETPHYS_DEFINE_WORLD_STAND_SPEC_MEMBERS(FNetPhysScenarioWorldForcesSpec)

void FNetPhysScenarioWorldForcesSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineStand(Context, TEXT("SC-WLD-05a"), TEXT("Radial force"), [this](FWorldStand& Stand) { PushBoxes(Stand, EForceStand::RadialForce); });
		DefineStand(Context, TEXT("SC-WLD-05b"), TEXT("Linear force"), [this](FWorldStand& Stand) { PushBoxes(Stand, EForceStand::LinearForce); });
		DefineStand(Context, TEXT("SC-WLD-05c"), TEXT("Radial impulse"), [this](FWorldStand& Stand) { PushBoxes(Stand, EForceStand::RadialImpulse); });
		DefineStand(Context, TEXT("SC-WLD-05d"), TEXT("Linear impulse"), [this](FWorldStand& Stand) { PushBoxes(Stand, EForceStand::LinearImpulse); });
		DefineStand(Context, TEXT("SC-WLD-05e"), TEXT("Angular impulse"), [this](FWorldStand& Stand) { PushBoxes(Stand, EForceStand::AngularImpulse); });
		DefineStand(Context, TEXT("SC-WLD-05f"), TEXT("Torque"), [this](FWorldStand& Stand) { PushBoxes(Stand, EForceStand::Torque); });
		DefineStand(Context, TEXT("SC-WLD-05g"), TEXT("Set linear velocity"), [this](FWorldStand& Stand) { PushBoxes(Stand, EForceStand::SetLinearVelocity); });
		DefineStand(Context, TEXT("SC-WLD-05h"), TEXT("Set angular velocity"), [this](FWorldStand& Stand) { PushBoxes(Stand, EForceStand::SetAngularVelocity); });
		DefineStand(Context, TEXT("SC-WLD-05i"), TEXT("Linear damping"), [this](FWorldStand& Stand) { DampBoxes(Stand, /*bAngular*/ false); });
		DefineStand(Context, TEXT("SC-WLD-05j"), TEXT("Angular damping"), [this](FWorldStand& Stand) { DampBoxes(Stand, /*bAngular*/ true); });
		DefineStand(Context, TEXT("SC-WLD-05l"), TEXT("Move object"), [this](FWorldStand& Stand) { MoveBox(Stand); });
	});
}

void FNetPhysScenarioWorldForcesSpec::PushBoxes(FWorldStand& Stand, EForceStand Kind)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const bool bRadial = Kind == EForceStand::RadialForce || Kind == EForceStand::RadialImpulse;
	const bool bAngular = Kind == EForceStand::AngularImpulse || Kind == EForceStand::Torque || Kind == EForceStand::SetAngularVelocity;
	const double Height = Host.GetBodyHalfHeight() + 1.0;
	const double RingRadius = 150.0;

	/** A radial stand has four boxes around the origin of the push, the others one box at it; all rest on the floor, so friction brings them to rest again. */
	TArray<FVector> Places;
	if (bRadial)
	{
		Places = { FVector(RingRadius, 0.0, Height), FVector(-RingRadius, 0.0, Height), FVector(0.0, RingRadius, Height), FVector(0.0, -RingRadius, Height) };
	}
	else
	{
		Places = { FVector(0.0, 0.0, Height) };
	}
	TArray<FNetPhysBodyId> Boxes;
	for (int32 BoxIndex = 0; BoxIndex < Places.Num(); ++BoxIndex)
	{
		Boxes.Add(Stand.SpawnBody(*FString::Printf(TEXT("Box%d"), BoxIndex), WorldStand::MakeBodyParams(Places[BoxIndex])));
	}
	if (!Stand.Begin())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();

	FNetPhysBodyPush Push;
	Push.Origin = FVector(0.0, 0.0, Height);
	Push.Radius = 400.0f;
	int32 NumPushFrames = 1;
	/** What the server's box is expected to do at the least: slide this far, or turn this fast at its peak. */
	double MinEffect = 0.0;
	switch (Kind)
	{
	case EForceStand::RadialForce:
		Push.Kind = ENetPhysBodyPush::RadialForce;
		Push.Strength = 4000.0f;
		NumPushFrames = NumForceFrames;
		MinEffect = 50.0;
		break;
	case EForceStand::LinearForce:
		Push.Kind = ENetPhysBodyPush::Force;
		Push.Vector = FVector(2000.0, 0.0, 0.0);
		NumPushFrames = NumForceFrames;
		MinEffect = 100.0;
		break;
	case EForceStand::RadialImpulse:
		Push.Kind = ENetPhysBodyPush::RadialImpulse;
		Push.Strength = 800.0f;
		MinEffect = 50.0;
		break;
	case EForceStand::LinearImpulse:
		Push.Kind = ENetPhysBodyPush::Impulse;
		Push.Vector = FVector(600.0, 0.0, 0.0);
		MinEffect = 150.0;
		break;
	case EForceStand::AngularImpulse:
		Push.Kind = ENetPhysBodyPush::AngularImpulse;
		Push.Vector = FVector(0.0, 0.0, 360.0);
		MinEffect = 180.0;
		break;
	case EForceStand::Torque:
		Push.Kind = ENetPhysBodyPush::Torque;
		/** Enough to turn a box whose four corners grip the floor. */
		Push.Vector = FVector(0.0, 0.0, 3600.0);
		NumPushFrames = NumForceFrames;
		MinEffect = 90.0;
		break;
	case EForceStand::SetLinearVelocity:
		MinEffect = 100.0;
		break;
	default:
		MinEffect = 180.0;
		break;
	}
	for (int32 FrameIndex = 0; FrameIndex < NumPushFrames; ++FrameIndex)
	{
		for (int32 BoxIndex = 0; BoxIndex < Boxes.Num(); ++BoxIndex)
		{
			if (Kind == EForceStand::SetLinearVelocity)
			{
				Host.SetBodyLinearVelocity(Boxes[BoxIndex], FWorldStand::ServerWorld, FVector(500.0, 0.0, 0.0));
			}
			else if (Kind == EForceStand::SetAngularVelocity)
			{
				Host.SetBodyAngularVelocity(Boxes[BoxIndex], FWorldStand::ServerWorld, FVector(0.0, 0.0, 360.0));
			}
			else
			{
				Host.PushBody(Boxes[BoxIndex], FWorldStand::ServerWorld, Push);
			}
		}
		Stand.Tick(1);
	}
	Stand.Tick(180);
	Stand.JudgeServerAtRest();

	double LeastEffect = TNumericLimits<double>::Max();
	for (int32 BoxIndex = 0; BoxIndex < Boxes.Num(); ++BoxIndex)
	{
		FNetPhysStateRow Row;
		double Effect = 0.0;
		if (bAngular)
		{
			Effect = MeasureServerPeakAngularSpeed(Boxes[BoxIndex], Stand.GetBaseServerFrame());
		}
		else if (Stand.FindLatest(FWorldStand::ServerWorld, Boxes[BoxIndex], Row))
		{
			/** Outward for a radial push, along X for a linear one. */
			Effect = bRadial ? Row.Position.Size2D() - RingRadius : Row.Position.X;
		}
		Stand.AddValue(FString::Printf(TEXT("%s.Box%d"), bAngular ? TEXT("ServerPeakDegPerSecond") : TEXT("ServerMovedCm"), BoxIndex), Effect);
		LeastEffect = FMath::Min(LeastEffect, Effect);
	}
	Stand.Check(TEXT("4"), LeastEffect >= MinEffect, bAngular
		? FString::Printf(TEXT("the server's box turned at %.2f deg/s at its fastest; at least %.0f deg/s expected of what was done to it"), LeastEffect, MinEffect)
		: FString::Printf(TEXT("the server's box that moved least came to rest %.2f cm %s where it was; at least %.0f cm expected of what was done to it"), LeastEffect, bRadial ? TEXT("further out than") : TEXT("along X from"), MinEffect));
	Stand.JudgeClientsAgree();
}

double FNetPhysScenarioWorldForcesSpec::MeasureServerPeakAngularSpeed(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FWorldStand::ServerWorld, Body.Index);
	double PeakSpeed = 0.0;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= LatestServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(FWorldStand::ServerWorld, Body.Index, ServerFrame, ENetPhysPass::Last, Row))
		{
			PeakSpeed = FMath::Max(PeakSpeed, FMath::RadiansToDegrees(Row.AngularVelocity.Size()));
		}
	}
	return PeakSpeed;
}

void FNetPhysScenarioWorldForcesSpec::DampBoxes(FWorldStand& Stand, bool bAngular)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** Two boxes that float and differ in one damping alone, given the same speed or the same spin: damping is all that stops them. */
	const float LowDamping = 1.0f;
	const float HighDamping = 4.0f;
	FNetPhysBodyParams LowParams = WorldStand::MakeBodyParams(FVector(0.0, -200.0, 300.0));
	LowParams.bEnableGravity = false;
	FNetPhysBodyParams HighParams = WorldStand::MakeBodyParams(FVector(0.0, 200.0, 300.0));
	HighParams.bEnableGravity = false;
	if (bAngular)
	{
		LowParams.AngularDamping = LowDamping;
		HighParams.AngularDamping = HighDamping;
	}
	else
	{
		LowParams.LinearDamping = LowDamping;
		HighParams.LinearDamping = HighDamping;
	}
	const FNetPhysBodyId Low = Stand.SpawnBody(TEXT("LowDamping"), LowParams);
	const FNetPhysBodyId High = Stand.SpawnBody(TEXT("HighDamping"), HighParams);
	if (!Stand.Begin())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();

	FNetPhysBodyPush Push;
	Push.Kind = bAngular ? ENetPhysBodyPush::AngularImpulse : ENetPhysBodyPush::Impulse;
	Push.Vector = bAngular ? FVector(0.0, 0.0, 120.0) : FVector(500.0, 0.0, 0.0);
	Host.PushBody(Low, FWorldStand::ServerWorld, Push);
	Host.PushBody(High, FWorldStand::ServerWorld, Push);
	Stand.Tick(270);
	Stand.JudgeServerAtRest();

	FNetPhysStateRow LowRow;
	FNetPhysStateRow HighRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Low, LowRow) && Stand.FindLatest(FWorldStand::ServerWorld, High, HighRow);
	/** Degrees turned from the start for the spin, cm travelled along X for the push. */
	const double LowEffect = bAngular ? FMath::RadiansToDegrees(LowRow.Rotation.AngularDistance(FQuat::Identity)) : LowRow.Position.X;
	const double HighEffect = bAngular ? FMath::RadiansToDegrees(HighRow.Rotation.AngularDistance(FQuat::Identity)) : HighRow.Position.X;
	const double MinHighEffect = bAngular ? 10.0 : 50.0;
	Stand.AddValue(TEXT("ServerEffect.LowDamping"), LowEffect);
	Stand.AddValue(TEXT("ServerEffect.HighDamping"), HighEffect);
	Stand.Check(TEXT("4"), bFound && HighEffect >= MinHighEffect && LowEffect >= 2.0 * HighEffect,
		FString::Printf(TEXT("the server's box with %s damping %.0f went %.2f %s and the one with damping %.0f went %.2f; the first expected at least twice as far as the second, and the second at least %.0f"),
			bAngular ? TEXT("angular") : TEXT("linear"), LowDamping, LowEffect, bAngular ? TEXT("deg") : TEXT("cm"), HighDamping, HighEffect, MinHighEffect));
	Stand.JudgeClientsAgree();
}

void FNetPhysScenarioWorldForcesSpec::MoveBox(FWorldStand& Stand)
{
	using namespace UE::NetPhysics::Tests;

	if (!Stand.SetUp())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FVector Start(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Box = Stand.SpawnBody(TEXT("Box"), WorldStand::MakeBodyParams(Start));
	if (!Stand.Begin())
	{
		return;
	}
	Stand.JudgeBodiesSimulate();

	/** The server sets the box down 300 cm away in one move that is not flagged as a teleport. */
	const FVector Target = Start + FVector(300.0, 0.0, 0.0);
	Host.TeleportBody(Box, Target, FQuat::Identity, ENetPhysTeleport::Unflagged);
	Stand.Tick(150);
	Stand.JudgeServerAtRest();

	FNetPhysStateRow ServerRow;
	const bool bFound = Stand.FindLatest(FWorldStand::ServerWorld, Box, ServerRow);
	const double OffTargetCm = FVector::Dist(ServerRow.Position, Target);
	Stand.AddValue(TEXT("ServerOffTargetCm"), OffTargetCm);
	Stand.Check(TEXT("4"), bFound && OffTargetCm <= 2.0, FString::Printf(TEXT("the server's box rests %.3f cm from where it was moved to, 300 cm from its start; at most 2 cm expected"), OffTargetCm));
	Stand.JudgeClientsAgree();
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
