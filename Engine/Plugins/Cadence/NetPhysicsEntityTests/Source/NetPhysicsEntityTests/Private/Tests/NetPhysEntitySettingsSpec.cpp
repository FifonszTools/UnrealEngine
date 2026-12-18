// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysEntityCases.h"
#include "NetPhysEntityHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Entity: the settings component of an entity body with a settings asset, and a trace against an entity moved on the same frame. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysEntitySettingsSpec, "Entity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** How long the owner smoothed the error of a correction away. */
	struct FSmoothing
	{
		int32 NumFramesSmoothing = 0;
		double MaxOffsetCm = 0.0;
	};

	/** Sets up a body whose settings asset asks for one second of error correction, and a plain body beside it. False when the fixture could not run. */
	bool SetUpSettingsAndPlainBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::FNetPhysBodyId& OutSettingsBody, UE::NetPhysics::Tests::FNetPhysBodyId& OutPlainBody);
	/** Moves both bodies 50 cm on the owner and watches the error offset of each for 60 frames. */
	void DisplaceAndWatch(UE::NetPhysics::Tests::FNetPhysBodyId SettingsBody, UE::NetPhysics::Tests::FNetPhysBodyId PlainBody, FSmoothing& OutSettings, FSmoothing& OutPlain);
	void RunErrorCorrectionFromAsset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunErrorCorrectionAfterRecreate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunThresholdFromAsset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunTraceAfterMove(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysEntityHost::ETeleportEntry Entry, bool bRawTrace);

	static constexpr double DisplacementCm = 50.0;
	static constexpr double ToleranceCm = 2.0;
	static constexpr float AssetCorrectionSeconds = 1.0f;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysEntitySettingsSpec)

void FNetPhysEntitySettingsSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ENT-15a The error correction time of the settings asset"), [this, Context]()
		{
			RunErrorCorrectionFromAsset(Context);
		});

		Case(TEXT("ENT-15b The error correction time of the settings asset after the particle was recreated"), [this, Context]()
		{
			RunErrorCorrectionAfterRecreate(Context);
		});

		Case(TEXT("ENT-15c The resimulation position threshold of the settings asset"), [this, Context]()
		{
			RunThresholdFromAsset(Context);
		});

		Case(TEXT("ENT-58a A trace on the frame a kinematic entity was moved by its global transform"), [this, Context]()
		{
			RunTraceAfterMove(Context, TEXT("ENT-58a"), FNetPhysEntityHost::ETeleportEntry::GlobalTransform, /*bRawTrace*/ false);
		});

		Case(TEXT("ENT-58b A trace on the frame a kinematic entity was moved by the rigid body's setters"), [this, Context]()
		{
			RunTraceAfterMove(Context, TEXT("ENT-58b"), FNetPhysEntityHost::ETeleportEntry::RigidBodySetters, /*bRawTrace*/ false);
		});

		Case(TEXT("ENT-58c A raw engine trace on the frame a kinematic entity was moved by its global transform"), [this, Context]()
		{
			RunTraceAfterMove(Context, TEXT("ENT-58c"), FNetPhysEntityHost::ETeleportEntry::GlobalTransform, /*bRawTrace*/ true);
		});
	});
}

bool FNetPhysEntitySettingsSpec::SetUpSettingsAndPlainBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::FNetPhysBodyId& OutSettingsBody, UE::NetPhysics::Tests::FNetPhysBodyId& OutPlainBody)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams SettingsParams = MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0));
	SettingsParams.bHasSettings = true;
	SettingsParams.Settings.bOverrideResimErrorInterpolationSettings = true;
	SettingsParams.Settings.ResimErrorCorrectionDuration = AssetCorrectionSeconds;
	OutSettingsBody = Host.SpawnBody(SettingsParams);
	OutPlainBody = Host.SpawnBody(MakeDriftingBodyParams(FVector(600.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0)));
	return TickUntilReady(Fixture, 45);
}

void FNetPhysEntitySettingsSpec::DisplaceAndWatch(UE::NetPhysics::Tests::FNetPhysBodyId SettingsBody, UE::NetPhysics::Tests::FNetPhysBodyId PlainBody, FSmoothing& OutSettings, FSmoothing& OutPlain)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	IHost& Host = Fixture.GetHost();
	Fixture.DisplaceOnClient(SettingsBody, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.DisplaceOnClient(PlainBody, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	OutSettings = FSmoothing();
	OutPlain = FSmoothing();
	for (int32 Frame = 0; Frame < 60; ++Frame)
	{
		Fixture.TickFrames(1);
		FNetPhysRenderedPose Pose;
		if (Host.GetRenderedPose(SettingsBody, OwnerWorld, Pose))
		{
			OutSettings.NumFramesSmoothing += Pose.ErrorOffsetAtTickEnd.Size() > 0.01 ? 1 : 0;
			OutSettings.MaxOffsetCm = FMath::Max(OutSettings.MaxOffsetCm, Pose.ErrorOffsetAtTickStart.Size());
		}
		if (Host.GetRenderedPose(PlainBody, OwnerWorld, Pose))
		{
			OutPlain.NumFramesSmoothing += Pose.ErrorOffsetAtTickEnd.Size() > 0.01 ? 1 : 0;
			OutPlain.MaxOffsetCm = FMath::Max(OutPlain.MaxOffsetCm, Pose.ErrorOffsetAtTickStart.Size());
		}
	}
}

void FNetPhysEntitySettingsSpec::RunErrorCorrectionFromAsset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	FNetPhysBodyId SettingsBody;
	FNetPhysBodyId PlainBody;
	if (!SetUpSettingsAndPlainBody(Context, SettingsBody, PlainBody))
	{
		return;
	}
	FSmoothing Settings;
	FSmoothing Plain;
	DisplaceAndWatch(SettingsBody, PlainBody, Settings, Plain);
	LogValue(TEXT("SettingsBody.FramesSmoothing"), Settings.NumFramesSmoothing);
	LogValue(TEXT("SettingsBody.MaxOffsetCm"), Settings.MaxOffsetCm);
	LogValue(TEXT("PlainBody.FramesSmoothing"), Plain.NumFramesSmoothing);
	LogValue(TEXT("PlainBody.MaxOffsetCm"), Plain.MaxOffsetCm);
	if (!Check(TEXT("ENT-15a.0"), Settings.MaxOffsetCm >= 0.5 * DisplacementCm && Plain.MaxOffsetCm >= 0.5 * DisplacementCm, FString::Printf(TEXT("a correction of %.0f cm left an error offset of up to %.2f cm on the body with settings and %.2f cm on the plain body; most of the correction expected on both"), DisplacementCm, Settings.MaxOffsetCm, Plain.MaxOffsetCm)))
	{
		return;
	}
	/** One second is 30 frames, of which the last few hold less than the 0.01 cm the count needs: 27 in the first clean run. The plain body keeps the project's time: 6. */
	const int32 AssetFrames = 27;
	Check(TEXT("ENT-15a.1"), FMath::Abs(Settings.NumFramesSmoothing - AssetFrames) <= 2 && Plain.NumFramesSmoothing < AssetFrames - 5,
		FString::Printf(TEXT("the body whose settings asset asks for %.1f s of error correction smoothed its offset away over %d frames (%d expected, 2 either way) and the plain body over %d (clearly fewer expected)"), AssetCorrectionSeconds, Settings.NumFramesSmoothing, AssetFrames, Plain.NumFramesSmoothing));
	RecorderHash.Add(Settings.NumFramesSmoothing);
	RecorderHash.Add(Plain.NumFramesSmoothing);
}

void FNetPhysEntitySettingsSpec::RunErrorCorrectionAfterRecreate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	FNetPhysBodyId SettingsBody;
	FNetPhysBodyId PlainBody;
	if (!SetUpSettingsAndPlainBody(Context, SettingsBody, PlainBody))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const Chaos::FConstPhysicsObjectHandle OwnerObjectBefore = Host.GetPhysicsObject(SettingsBody, OwnerWorld);
	EntityHost.SetServerMeshCollision(SettingsBody, false, false);
	Fixture.TickPhysicsFrames(10);
	EntityHost.SetServerMeshCollision(SettingsBody, true, true);
	const bool bBack = Fixture.TickUntilBodiesReplicated(120);
	Host.SetBodyLinearVelocity(SettingsBody, ServerWorld, FVector(0.0, 30.0, 0.0));
	Fixture.TickPhysicsFrames(45);
	if (!Check(TEXT("ENT-15b.0"), bBack && Host.GetPhysicsObject(SettingsBody, OwnerWorld) != OwnerObjectBefore, TEXT("after collidable and queryable went off and on the body with settings has another physics object on the owner")))
	{
		return;
	}
	FSmoothing Settings;
	FSmoothing Plain;
	DisplaceAndWatch(SettingsBody, PlainBody, Settings, Plain);
	LogValue(TEXT("SettingsBody.FramesSmoothing"), Settings.NumFramesSmoothing);
	LogValue(TEXT("SettingsBody.MaxOffsetCm"), Settings.MaxOffsetCm);
	LogValue(TEXT("PlainBody.FramesSmoothing"), Plain.NumFramesSmoothing);
	const int32 AssetFrames = 27;
	Check(TEXT("ENT-15b.1"), Settings.MaxOffsetCm >= 0.5 * DisplacementCm && FMath::Abs(Settings.NumFramesSmoothing - AssetFrames) <= 2,
		FString::Printf(TEXT("on its new physics object the body whose settings asset asks for %.1f s of error correction had an offset of up to %.2f cm and smoothed it away over %d frames; %d expected, 2 either way (the plain body: %d): the settings apply again when the particle changes"), AssetCorrectionSeconds, Settings.MaxOffsetCm, Settings.NumFramesSmoothing, AssetFrames, Plain.NumFramesSmoothing));
	RecorderHash.Add(Settings.NumFramesSmoothing);
}

void FNetPhysEntitySettingsSpec::RunThresholdFromAsset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams SettingsParams = MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0));
	SettingsParams.bHasSettings = true;
	SettingsParams.Settings.bOverrideResimulationErrorPositionThreshold = true;
	SettingsParams.Settings.ResimulationErrorPositionThreshold = 30.0f;
	const FNetPhysBodyId SettingsBody = Host.SpawnBody(SettingsParams);
	const FNetPhysBodyId PlainBody = Host.SpawnBody(MakeDriftingBodyParams(FVector(600.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0)));
	if (!TickUntilReady(Fixture, 45))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	/** 20 cm: over the project's threshold, under the 30 cm of the asset. */
	const int32 NumResimsBeforePlain = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(PlainBody, OwnerClient, FVector(20.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(45);
	const int32 NumPlainResims = Recorder.NumResims(OwnerWorld) - NumResimsBeforePlain;
	const int32 NumResimsBeforeSettings = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(SettingsBody, OwnerClient, FVector(20.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(45);
	const int32 NumSettingsResims = Recorder.NumResims(OwnerWorld) - NumResimsBeforeSettings;
	const double SettingsErrorCm = MeasureErrorNow(Fixture, SettingsBody, OwnerWorld);
	LogValue(TEXT("PlainBody.Resims"), NumPlainResims);
	LogValue(TEXT("SettingsBody.Resims"), NumSettingsResims);
	LogValue(TEXT("SettingsBody.OwnerErrorCm"), SettingsErrorCm);
	if (!Check(TEXT("ENT-15c.0"), NumPlainResims == 1, FString::Printf(TEXT("a 20 cm displacement of the plain body was corrected with %d resimulations; one expected at the project's threshold"), NumPlainResims)))
	{
		return;
	}
	Check(TEXT("ENT-15c.1"), NumSettingsResims == 0 && SettingsErrorCm >= 18.0, FString::Printf(TEXT("a 20 cm displacement of the body whose settings asset sets a 30 cm position threshold was followed by %d resimulations and left it %.2f cm from the server's; none and 20 cm expected: the body's own threshold applies"), NumSettingsResims, SettingsErrorCm));
	RecorderHash.Add(NumPlainResims);
	RecorderHash.Add(NumSettingsResims);
}

void FNetPhysEntitySettingsSpec::RunTraceAfterMove(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysEntityHost::ETeleportEntry Entry, bool bRawTrace)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 300.0);
	BodyParams.bSimulatePhysics = false;
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(BodyParams);
	if (!TickUntilReady(Fixture, 10))
	{
		return;
	}
	/** In each world, with no tick in between: a trace through the old place, the move, a trace through the new place and one through the old. */
	const auto Trace = [&EntityHost, Body, bRawTrace](int32 WorldIndex, double X, FVector& OutHit)
	{
		const FVector Start(X, -500.0, 300.0);
		const FVector End(X, 500.0, 300.0);
		return bRawTrace ? EntityHost.TraceBodyRaw(Body, WorldIndex, Start, End, OutHit) : EntityHost.TraceBody(Body, WorldIndex, Start, End, OutHit);
	};
	int32 NumWorldsHitBefore = 0;
	int32 NumWorldsHitAtNewPlace = 0;
	int32 NumWorldsStillHitAtOldPlace = 0;
	double MaxHitErrorCm = 0.0;
	for (int32 WorldIndex = OwnerWorld; WorldIndex >= ServerWorld; --WorldIndex)
	{
		FVector Hit = FVector::ZeroVector;
		NumWorldsHitBefore += Trace(WorldIndex, 0.0, Hit) ? 1 : 0;
		EntityHost.TeleportBodyBy(Body, WorldIndex, Entry, FVector(300.0, 0.0, 300.0), FQuat::Identity);
		if (Trace(WorldIndex, 300.0, Hit))
		{
			++NumWorldsHitAtNewPlace;
			MaxHitErrorCm = FMath::Max(MaxHitErrorCm, FVector::Dist(Hit, FVector(300.0, -50.0, 300.0)));
		}
		NumWorldsStillHitAtOldPlace += Trace(WorldIndex, 0.0, Hit) ? 1 : 0;
	}
	LogValue(TEXT("WorldsHitBefore"), NumWorldsHitBefore);
	LogValue(TEXT("WorldsHitAtNewPlace"), NumWorldsHitAtNewPlace);
	LogValue(TEXT("WorldsStillHitAtOldPlace"), NumWorldsStillHitAtOldPlace);
	LogValue(TEXT("MaxHitErrorCm"), MaxHitErrorCm);
	if (!Check(*FString::Printf(TEXT("%s.0"), Id), NumWorldsHitBefore == 2, FString::Printf(TEXT("before the move a trace through the body's place hit it in %d of 2 worlds"), NumWorldsHitBefore)))
	{
		return;
	}
	if (bRawTrace)
	{
		/** Characterization, by design: an engine query that bypasses the framework does not push the frame's entity moves onto their bodies first, as every query of the framework does. */
		Check(*FString::Printf(TEXT("%s.1"), Id), NumWorldsHitAtNewPlace == 0 && NumWorldsStillHitAtOldPlace == 2, FString::Printf(TEXT("on the frame the entity was moved 300 cm, on the server and on a client, a raw engine trace through the new place hit the body in %d of 2 worlds and one through the old place in %d; 0 and 2 expected: the body is moved when the framework next pushes entity moves"), NumWorldsHitAtNewPlace, NumWorldsStillHitAtOldPlace));
		RecorderHash.Add(NumWorldsHitAtNewPlace);
		RecorderHash.Add(NumWorldsStillHitAtOldPlace);
		return;
	}
	Check(*FString::Printf(TEXT("%s.1"), Id), NumWorldsHitAtNewPlace == 2 && NumWorldsStillHitAtOldPlace == 0 && MaxHitErrorCm <= 1.0, FString::Printf(TEXT("on the frame the entity was moved 300 cm, on the server and on a client, a trace through the new place hit the body in %d of 2 worlds (at most %.2f cm from its face) and a trace through the old place still hit it in %d; 2 and 0 expected: the hit is at the new position"), NumWorldsHitAtNewPlace, MaxHitErrorCm, NumWorldsStillHitAtOldPlace));
	RecorderHash.Add(NumWorldsHitAtNewPlace);
	RecorderHash.Add(NumWorldsStillHitAtOldPlace);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
