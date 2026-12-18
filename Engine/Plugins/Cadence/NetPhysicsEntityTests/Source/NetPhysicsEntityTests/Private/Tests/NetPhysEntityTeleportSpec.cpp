// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysEntityCases.h"
#include "NetPhysEntityHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Entity: the entry points that move an entity body to another place, and what a transform or scale write does to a moving body. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityTeleportSpec, "Entity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What a write on the server did to a drifting body, as every machine shows it over the frames after. */
	struct FWriteOutcome
	{
		UE::NetPhysics::Tests::FNetPhysStateRow ServerBefore;
		UE::NetPhysics::Tests::FNetPhysStateRow ServerAfter;
		int32 WriteServerFrame = 0;
		int32 LastServerFrame = 0;
		int32 ServerSeqAdvance = 0;
		int32 ClientSeqAdvance[2] = { 0, 0 };
		int32 NumResims[2] = { 0, 0 };
		/** Frames a client's body, first or last pass, or its entity transform was between the old and the new place. */
		int32 NumRowsBetween[2] = { 0, 0 };
		int32 NumRenderedBetween[2] = { 0, 0 };
		/** Frames a client's body stood still while the server's moved, as the client first simulated them. */
		int32 NumFramesStoppedAhead[2] = { 0, 0 };
		double PositionErrorCm[2] = { 0.0, 0.0 };
		double VelocityError[2] = { 0.0, 0.0 };
		bool bValid = false;
	};

	/** Sets up one body drifting at Velocity and returns it once every machine predicts it quietly; invalid when the set-up failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SetUpDriftingBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FVector& Velocity);
	/** Runs Write on the server, ticks NumFrames and measures. MoveX is how far along X the write moves the body, 0 when it moves nothing. */
	FWriteOutcome MeasureServerWrite(UE::NetPhysics::Tests::FNetPhysBodyId Body, double MoveX, int32 NumFrames, TFunctionRef<void(const UE::NetPhysics::Tests::FNetPhysStateRow&)> Write);
	void LogOutcome(const FWriteOutcome& Outcome);

	void RunTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysEntityHost::ETeleportEntry Entry, bool bVelocityKept);
	void RunScaleReachesBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, const FVector& Velocity);
	void RunZeroScale(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunScaleOnMovingBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunTransformOnMovingBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr double TeleportCm = 150.0;
	static constexpr double BetweenMarginCm = 15.0;
	static constexpr double ToleranceCm = 2.0;
	static constexpr double VelocityTolerance = 1.0;
	/** Frames judged after a write: enough for the server's state to reach a client and be applied, fewer than a body at rest needs to fall asleep. */
	static constexpr int32 NumFramesJudged = 14;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityTeleportSpec)

void FNetPhysEntityTeleportSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ENT-09a Teleport by a write of the entity's global transform"), [this, Context]()
		{
			RunTeleport(Context, TEXT("ENT-09a"), FNetPhysEntityHost::ETeleportEntry::GlobalTransform, /*bVelocityKept*/ true);
		});

		Case(TEXT("ENT-09b Teleport by the rigid body's translation and rotation setters"), [this, Context]()
		{
			RunTeleport(Context, TEXT("ENT-09b"), FNetPhysEntityHost::ETeleportEntry::RigidBodySetters, /*bVelocityKept*/ true);
		});

		Case(TEXT("ENT-09c Teleport by the physics transform write of the physics properties"), [this, Context]()
		{
			RunTeleport(Context, TEXT("ENT-09c"), FNetPhysEntityHost::ETeleportEntry::PhysicsTransform, /*bVelocityKept*/ false);
		});

		Case(TEXT("ENT-09d Teleport by the rigid body's mass translation setter"), [this, Context]()
		{
			RunTeleport(Context, TEXT("ENT-09d"), FNetPhysEntityHost::ETeleportEntry::MassTranslation, /*bVelocityKept*/ true);
		});

		Case(TEXT("ENT-06a Scale changed on a moving dynamic entity"), [this, Context]()
		{
			RunScaleReachesBody(Context, TEXT("ENT-06a"), FVector(0.0, 30.0, 0.0));
		});

		Case(TEXT("ENT-06b Scale changed on a dynamic entity at rest"), [this, Context]()
		{
			RunScaleReachesBody(Context, TEXT("ENT-06b"), FVector::ZeroVector);
		});

		Case(TEXT("ENT-06c A zero scale on a dynamic entity"), [this, Context]()
		{
			RunZeroScale(Context);
		});

		Case(TEXT("ENT-29a A scale change on a moving dynamic body"), [this, Context]()
		{
			RunScaleOnMovingBody(Context);
		});

		Case(TEXT("ENT-29b A global transform write on a moving dynamic body"), [this, Context]()
		{
			RunTransformOnMovingBody(Context);
		});
	});
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysEntityTeleportSpec::SetUpDriftingBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FVector& Velocity)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return FNetPhysBodyId();
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), Velocity));
	if (!TickUntilReady(Fixture, 45))
	{
		return FNetPhysBodyId();
	}
	return Body;
}

FNetPhysEntityTeleportSpec::FWriteOutcome FNetPhysEntityTeleportSpec::MeasureServerWrite(UE::NetPhysics::Tests::FNetPhysBodyId Body, double MoveX, int32 NumFrames, TFunctionRef<void(const UE::NetPhysics::Tests::FNetPhysStateRow&)> Write)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	FWriteOutcome Outcome;
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	if (!GetLatestState(Fixture, ServerWorld, Body, Outcome.ServerBefore))
	{
		return Outcome;
	}
	const int32 SeqBefore[3] = { EntityHost.GetMovementTeleportSeq(Body, ServerWorld), EntityHost.GetMovementTeleportSeq(Body, OwnerWorld), EntityHost.GetMovementTeleportSeq(Body, ObserverWorld) };
	const int32 NumResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	Outcome.WriteServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	Write(Outcome.ServerBefore);

	const double BetweenFromX = Outcome.ServerBefore.Position.X + BetweenMarginCm;
	const double BetweenToX = Outcome.ServerBefore.Position.X + MoveX - BetweenMarginCm;
	for (int32 Frame = 0; Frame < NumFrames; ++Frame)
	{
		Fixture.TickFrames(1);
		for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
		{
			const double RenderedX = EntityHost.GetBodyGlobalTransform(Body, FNetPhysFixture::GetClientWorldIndex(ClientIndex)).GetLocation().X;
			Outcome.NumRenderedBetween[ClientIndex] += (RenderedX > BetweenFromX && RenderedX < BetweenToX) ? 1 : 0;
		}
	}

	Outcome.LastServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	Outcome.bValid = Recorder.FindState(ServerWorld, Body.Index, Outcome.LastServerFrame, ENetPhysPass::Last, Outcome.ServerAfter);
	Outcome.ServerSeqAdvance = EntityHost.GetMovementTeleportSeq(Body, ServerWorld) - SeqBefore[0];
	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		Outcome.ClientSeqAdvance[ClientIndex] = EntityHost.GetMovementTeleportSeq(Body, ClientWorld) - SeqBefore[1 + ClientIndex];
		Outcome.NumResims[ClientIndex] = Recorder.NumResims(ClientWorld) - NumResimsBefore[ClientIndex];
		for (int32 Frame = Outcome.WriteServerFrame - 2; Frame <= Outcome.LastServerFrame; ++Frame)
		{
			FNetPhysStateRow FirstRow;
			FNetPhysStateRow LastRow;
			FNetPhysStateRow ServerRow;
			if (!Recorder.FindState(ClientWorld, Body.Index, Frame, ENetPhysPass::First, FirstRow) || !Recorder.FindState(ClientWorld, Body.Index, Frame, ENetPhysPass::Last, LastRow) || !Recorder.FindState(ServerWorld, Body.Index, Frame, ENetPhysPass::Last, ServerRow))
			{
				continue;
			}
			const bool bFirstBetween = FirstRow.Position.X > BetweenFromX && FirstRow.Position.X < BetweenToX;
			const bool bLastBetween = LastRow.Position.X > BetweenFromX && LastRow.Position.X < BetweenToX;
			Outcome.NumRowsBetween[ClientIndex] += (bFirstBetween || bLastBetween) ? 1 : 0;
			Outcome.NumFramesStoppedAhead[ClientIndex] += (FirstRow.LinearVelocity.Size() < VelocityTolerance && ServerRow.LinearVelocity.Size() > 10.0) ? 1 : 0;
		}
		Outcome.PositionErrorCm[ClientIndex] = MeasureErrorNow(Fixture, Body, ClientWorld, 3);
		Outcome.VelocityError[ClientIndex] = MeasureVelocityErrorNow(Fixture, Body, ClientWorld);
	}
	LogOutcome(Outcome);
	return Outcome;
}

void FNetPhysEntityTeleportSpec::LogOutcome(const FWriteOutcome& Outcome)
{
	LogValue(TEXT("ServerSpeedBefore"), Outcome.ServerBefore.LinearVelocity.Size());
	LogValue(TEXT("ServerSpeedAfter"), Outcome.ServerAfter.LinearVelocity.Size());
	LogValue(TEXT("ServerMovedCm"), FVector::Dist(Outcome.ServerAfter.Position, Outcome.ServerBefore.Position));
	LogValue(TEXT("ServerSeqAdvance"), Outcome.ServerSeqAdvance);
	LogValue(TEXT("OwnerSeqAdvance"), Outcome.ClientSeqAdvance[0]);
	LogValue(TEXT("ObserverSeqAdvance"), Outcome.ClientSeqAdvance[1]);
	LogValue(TEXT("OwnerResims"), Outcome.NumResims[0]);
	LogValue(TEXT("ObserverResims"), Outcome.NumResims[1]);
	LogValue(TEXT("OwnerRowsBetween"), Outcome.NumRowsBetween[0]);
	LogValue(TEXT("ObserverRowsBetween"), Outcome.NumRowsBetween[1]);
	LogValue(TEXT("OwnerRenderedBetween"), Outcome.NumRenderedBetween[0]);
	LogValue(TEXT("ObserverRenderedBetween"), Outcome.NumRenderedBetween[1]);
	LogValue(TEXT("OwnerFramesStoppedAhead"), Outcome.NumFramesStoppedAhead[0]);
	LogValue(TEXT("ObserverFramesStoppedAhead"), Outcome.NumFramesStoppedAhead[1]);
	LogValue(TEXT("OwnerErrorCm"), Outcome.PositionErrorCm[0]);
	LogValue(TEXT("ObserverErrorCm"), Outcome.PositionErrorCm[1]);
	LogValue(TEXT("OwnerVelocityError"), Outcome.VelocityError[0]);
	LogValue(TEXT("ObserverVelocityError"), Outcome.VelocityError[1]);
}

void FNetPhysEntityTeleportSpec::RunTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysEntityHost::ETeleportEntry Entry, bool bVelocityKept)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context, FVector(0.0, 30.0, 0.0));
	if (!Body.IsValid())
	{
		return;
	}
	const FWriteOutcome Outcome = MeasureServerWrite(Body, TeleportCm, NumFramesJudged, [this, Body, Entry](const FNetPhysStateRow& ServerRow)
	{
		GetEntityHost(Fixture).TeleportBodyBy(Body, ServerWorld, Entry, ServerRow.Position + FVector(TeleportCm, 0.0, 0.0), ServerRow.Rotation);
	});
	if (!Check(*FString::Printf(TEXT("%s.0"), Id), Outcome.bValid && Outcome.ServerAfter.Position.X - Outcome.ServerBefore.Position.X > TeleportCm - ToleranceCm, FString::Printf(TEXT("the server's body moved %.2f cm along X; %.0f cm expected"), Outcome.ServerAfter.Position.X - Outcome.ServerBefore.Position.X, TeleportCm)))
	{
		return;
	}
	Check(*FString::Printf(TEXT("%s.1"), Id), Outcome.ServerSeqAdvance == 1 && Outcome.ClientSeqAdvance[0] == 1 && Outcome.ClientSeqAdvance[1] == 1,
		FString::Printf(TEXT("the teleport sequence of the body's movement state advanced by %d on the server, %d on the owner and %d on the observer; exactly one teleport expected on each"), Outcome.ServerSeqAdvance, Outcome.ClientSeqAdvance[0], Outcome.ClientSeqAdvance[1]));
	Check(*FString::Printf(TEXT("%s.2"), Id), Outcome.NumRowsBetween[0] == 0 && Outcome.NumRowsBetween[1] == 0 && Outcome.NumRenderedBetween[0] == 0 && Outcome.NumRenderedBetween[1] == 0,
		FString::Printf(TEXT("frames between the old and the new place: the owner's body on %d, its entity transform on %d; the observer's body on %d, its entity transform on %d; none expected, a teleport is not interpolated through space"), Outcome.NumRowsBetween[0], Outcome.NumRenderedBetween[0], Outcome.NumRowsBetween[1], Outcome.NumRenderedBetween[1]));
	/** A Resimulation target applies a teleport with the one resimulation that rewinds to its frame. */
	Check(*FString::Printf(TEXT("%s.3"), Id), Outcome.NumResims[0] <= 1 && Outcome.NumResims[1] <= 1, FString::Printf(TEXT("the owner resimulated %d times and the observer %d times in the %d frames after the teleport; at most the one that applies it expected"), Outcome.NumResims[0], Outcome.NumResims[1], NumFramesJudged));
	Check(*FString::Printf(TEXT("%s.4"), Id), Outcome.PositionErrorCm[0] <= ToleranceCm && Outcome.PositionErrorCm[1] <= ToleranceCm && Outcome.VelocityError[0] <= VelocityTolerance && Outcome.VelocityError[1] <= VelocityTolerance,
		FString::Printf(TEXT("after the teleport the owner's body is %.3f cm and %.3f cm/s from the server's and the observer's %.3f cm and %.3f cm/s; tolerances %.1f cm and %.1f cm/s"), Outcome.PositionErrorCm[0], Outcome.VelocityError[0], Outcome.PositionErrorCm[1], Outcome.VelocityError[1], ToleranceCm, VelocityTolerance));
	/** Characterization: what this entry point does to the velocity of the body it moves. */
	const bool bServerKeptVelocity = FVector::Dist(Outcome.ServerAfter.LinearVelocity, Outcome.ServerBefore.LinearVelocity) <= VelocityTolerance;
	const bool bServerZeroedVelocity = Outcome.ServerAfter.LinearVelocity.Size() <= VelocityTolerance;
	Check(*FString::Printf(TEXT("%s.5"), Id), bVelocityKept ? bServerKeptVelocity : bServerZeroedVelocity, FString::Printf(TEXT("the server's body moved at %.2f cm/s before the teleport and %.2f cm/s after; this entry point %s"), Outcome.ServerBefore.LinearVelocity.Size(), Outcome.ServerAfter.LinearVelocity.Size(), bVelocityKept ? TEXT("keeps the velocity") : TEXT("zeroes the velocity")));
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Outcome.WriteServerFrame);
}

void FNetPhysEntityTeleportSpec::RunScaleReachesBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, const FVector& Velocity)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context, Velocity);
	if (!Body.IsValid())
	{
		return;
	}
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const FVector ScaleBefore = EntityHost.GetBodyInstanceScale(Body, ServerWorld);
	const FVector NewScale = ScaleBefore * 2.0;
	EntityHost.SetBodyScale(Body, ServerWorld, NewScale);
	Fixture.TickPhysicsFrames(NumFramesJudged);
	const FVector ServerScale = EntityHost.GetBodyInstanceScale(Body, ServerWorld);
	const FVector OwnerScale = EntityHost.GetBodyInstanceScale(Body, OwnerWorld);
	const FVector ObserverScale = EntityHost.GetBodyInstanceScale(Body, ObserverWorld);
	LogValue(TEXT("ServerScaleX"), ServerScale.X);
	LogValue(TEXT("OwnerScaleX"), OwnerScale.X);
	LogValue(TEXT("ObserverScaleX"), ObserverScale.X);
	Check(*FString::Printf(TEXT("%s.1"), Id), ServerScale.Equals(NewScale, 0.001) && OwnerScale.Equals(NewScale, 0.001) && ObserverScale.Equals(NewScale, 0.001),
		FString::Printf(TEXT("%d frames after the entity's scale went from %s to %s on the server the physics body has scale %s on the server, %s on the owner and %s on the observer; the new scale expected on all"), NumFramesJudged, *ScaleBefore.ToString(), *NewScale.ToString(), *ServerScale.ToString(), *OwnerScale.ToString(), *ObserverScale.ToString()));
	RecorderHash.Add(static_cast<int32>(ServerScale.X * 100.0));
	RecorderHash.Add(static_cast<int32>(OwnerScale.X * 100.0));
	RecorderHash.Add(static_cast<int32>(ObserverScale.X * 100.0));
}

void FNetPhysEntityTeleportSpec::RunZeroScale(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context, FVector(0.0, 30.0, 0.0));
	if (!Body.IsValid())
	{
		return;
	}
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	EntityHost.SetBodyScale(Body, ServerWorld, FVector::ZeroVector);
	Fixture.TickPhysicsFrames(NumFramesJudged);
	const FVector ServerScale = EntityHost.GetBodyInstanceScale(Body, ServerWorld);
	const FVector OwnerScale = EntityHost.GetBodyInstanceScale(Body, OwnerWorld);
	const FVector ObserverScale = EntityHost.GetBodyInstanceScale(Body, ObserverWorld);
	LogValue(TEXT("ServerScaleX"), ServerScale.X);
	LogValue(TEXT("OwnerScaleX"), OwnerScale.X);
	LogValue(TEXT("ObserverScaleX"), ObserverScale.X);
	const double MinScale = FMath::Min3(ServerScale.GetAbsMin(), OwnerScale.GetAbsMin(), ObserverScale.GetAbsMin());
	LogValue(TEXT("SmallestScaleComponent"), MinScale);
	Check(TEXT("ENT-06c.1"), MinScale > 0.0, FString::Printf(TEXT("after the entity's scale was set to zero on the server the smallest scale component of the physics body on any machine is %.3g; none may be zero"), MinScale));
	Check(TEXT("ENT-06c.2"), OwnerScale.Equals(ServerScale, 0.001) && ObserverScale.Equals(ServerScale, 0.001), TEXT("the client bodies have the scale of the server's body"));
	RecorderHash.Add(static_cast<int32>(ServerScale.X * 100.0));
	RecorderHash.Add(static_cast<int32>(OwnerScale.X * 100.0));
}

void FNetPhysEntityTeleportSpec::RunScaleOnMovingBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context, FVector(0.0, 30.0, 0.0));
	if (!Body.IsValid())
	{
		return;
	}
	const FWriteOutcome Outcome = MeasureServerWrite(Body, 0.0, NumFramesJudged, [this, Body](const FNetPhysStateRow&)
	{
		FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
		EntityHost.SetBodyScale(Body, ServerWorld, EntityHost.GetBodyInstanceScale(Body, ServerWorld) * 2.0);
	});
	if (!Check(TEXT("ENT-29a.0"), Outcome.bValid, TEXT("the server recorded the body after the scale change")))
	{
		return;
	}
	const double ServerVelocityChange = FVector::Dist(Outcome.ServerAfter.LinearVelocity, Outcome.ServerBefore.LinearVelocity);
	Check(TEXT("ENT-29a.1"), ServerVelocityChange <= VelocityTolerance, FString::Printf(TEXT("the server's body moved at %.2f cm/s before its scale changed and %.2f cm/s after; the velocity is expected to survive a scale change"), Outcome.ServerBefore.LinearVelocity.Size(), Outcome.ServerAfter.LinearVelocity.Size()));
	Check(TEXT("ENT-29a.2"), Outcome.VelocityError[0] <= VelocityTolerance && Outcome.VelocityError[1] <= VelocityTolerance, FString::Printf(TEXT("after the scale change the owner's velocity is %.3f cm/s and the observer's %.3f cm/s from the server's; tolerance %.1f cm/s"), Outcome.VelocityError[0], Outcome.VelocityError[1], VelocityTolerance));
	Check(TEXT("ENT-29a.3"), Outcome.NumResims[0] <= 1 && Outcome.NumResims[1] <= 1, FString::Printf(TEXT("the owner resimulated %d times and the observer %d times in the %d frames after the scale change; at most one correction expected"), Outcome.NumResims[0], Outcome.NumResims[1], NumFramesJudged));
	Check(TEXT("ENT-29a.4"), Outcome.NumFramesStoppedAhead[0] == 0 && Outcome.NumFramesStoppedAhead[1] == 0, FString::Printf(TEXT("frames a client first simulated with its body stopped while the server's moved: owner %d, observer %d; none expected, a client does not reset the velocity at its own receive frame"), Outcome.NumFramesStoppedAhead[0], Outcome.NumFramesStoppedAhead[1]));
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Outcome.WriteServerFrame);
}

void FNetPhysEntityTeleportSpec::RunTransformOnMovingBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpDriftingBody(Context, FVector(0.0, 30.0, 0.0));
	if (!Body.IsValid())
	{
		return;
	}
	const FWriteOutcome Outcome = MeasureServerWrite(Body, TeleportCm, NumFramesJudged, [this, Body](const FNetPhysStateRow& ServerRow)
	{
		GetEntityHost(Fixture).TeleportBodyBy(Body, ServerWorld, FNetPhysEntityHost::ETeleportEntry::GlobalTransform, ServerRow.Position + FVector(TeleportCm, 0.0, 0.0), ServerRow.Rotation);
	});
	if (!Check(TEXT("ENT-29b.0"), Outcome.bValid, TEXT("the server recorded the body after the transform write")))
	{
		return;
	}
	Check(TEXT("ENT-29b.1"), Outcome.VelocityError[0] <= VelocityTolerance && Outcome.VelocityError[1] <= VelocityTolerance, FString::Printf(TEXT("after the transform write the owner's velocity is %.3f cm/s and the observer's %.3f cm/s from the server's; tolerance %.1f cm/s"), Outcome.VelocityError[0], Outcome.VelocityError[1], VelocityTolerance));
	Check(TEXT("ENT-29b.2"), Outcome.NumResims[0] <= 1 && Outcome.NumResims[1] <= 1, FString::Printf(TEXT("the owner resimulated %d times and the observer %d times in the %d frames after the transform write; at most one correction expected"), Outcome.NumResims[0], Outcome.NumResims[1], NumFramesJudged));
	Check(TEXT("ENT-29b.3"), Outcome.NumFramesStoppedAhead[0] == 0 && Outcome.NumFramesStoppedAhead[1] == 0, FString::Printf(TEXT("frames a client first simulated with its body stopped while the server's moved: owner %d, observer %d; none expected"), Outcome.NumFramesStoppedAhead[0], Outcome.NumFramesStoppedAhead[1]));
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Outcome.WriteServerFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
