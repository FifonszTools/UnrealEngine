// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysCadenceCases.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Error under each driver: what the game thread shows of a simulated body whose physics state a resimulation moved. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceErrorSpec, "Flow.Error", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunShownPoseAcrossResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** Ticks NumFrames engine frames and appends what the owner's game thread shows of the body after each, and the resimulations the owner had run by then. */
	void SampleOwnerPoses(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumFrames, TArray<UE::NetPhysics::Tests::FNetPhysRenderedPose>& OutPoses, TArray<int32>& OutNumResims);

	static constexpr double DisplacementCm = 50.0;
	/** The largest move per frame of the shown position while a 50 cm offset decays over the default 0.3 s: 7.14 cm in the first clean run of the kit's own driver, times 1.5. */
	static constexpr double MaxShownStepCm = 10.7;
	static constexpr double HeadToleranceCm = 0.5;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceErrorSpec)

void FNetPhysCadenceErrorSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	const TArray<FName> EveryDriver = CadenceCases::GetEveryDriver();
	ForEachHostAndDriverOf(EveryDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ERR-08 The shown pose of a simulated body across a resimulation"), [this, Context]()
		{
			RunShownPoseAcrossResim(Context);
		}, ENetPhysHostCapability::Body);
	});
}

void FNetPhysCadenceErrorSpec::SampleOwnerPoses(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumFrames, TArray<UE::NetPhysics::Tests::FNetPhysRenderedPose>& OutPoses, TArray<int32>& OutNumResims)
{
	using namespace UE::NetPhysics::Tests;

	for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
	{
		Fixture.TickFrames(1);
		FNetPhysRenderedPose Pose;
		Fixture.GetHost().GetRenderedPose(Body, CadenceCases::OwnerWorld, Pose);
		OutPoses.Add(Pose);
		OutNumResims.Add(Fixture.GetRecorder().NumResims(CadenceCases::OwnerWorld));
	}
}

void FNetPhysCadenceErrorSpec::RunShownPoseAcrossResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	if (IsCadenceDriver(Context.Driver) && !Check(TEXT("Setup.Engaged"), TickUntilEngaged(Fixture), TEXT("Cadence runs in the server world and in every client world within 300 engine frames")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();

	TArray<FNetPhysRenderedPose> Poses;
	TArray<int32> NumResimsAtPose;
	SampleOwnerPoses(Body, 5, Poses, NumResimsAtPose);
	const FVector RestPosition = Poses.Last().Position;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 DisplaceIndex = Poses.Num() - 1;
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	SampleOwnerPoses(Body, 45, Poses, NumResimsAtPose);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	int32 ResimIndex = INDEX_NONE;
	for (int32 PoseIndex = DisplaceIndex + 1; PoseIndex < Poses.Num() && ResimIndex == INDEX_NONE; ++PoseIndex)
	{
		ResimIndex = NumResimsAtPose[PoseIndex] > NumResimsBefore ? PoseIndex : INDEX_NONE;
	}
	LogValue(TEXT("Resims"), NumResims);
	if (!Check(TEXT("ERR-08.Resim"), NumResims == 1 && ResimIndex != INDEX_NONE, FString::Printf(TEXT("the owner corrected the %.0f cm displacement with %d resimulations, one expected"), DisplacementCm, NumResims)))
	{
		return;
	}

	/** The physics state itself jumps back by the displacement in one step: the resimulation's head against the last step before it. */
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	const int32 HeadServerFrame = Resim.StartServerFrame + Resim.NumSteps;
	FNetPhysStateRow BeforeRow;
	FNetPhysStateRow HeadRow;
	const bool bHasRows = Recorder.FindState(OwnerWorld, Body.Index, HeadServerFrame - 1, ENetPhysPass::First, BeforeRow) && Recorder.FindState(OwnerWorld, Body.Index, HeadServerFrame, ENetPhysPass::Last, HeadRow);
	const double PhysicsStepCm = bHasRows ? FVector::Dist(BeforeRow.Position, HeadRow.Position) : 0.0;
	LogValue(TEXT("PhysicsStepCm"), PhysicsStepCm);
	Check(TEXT("ERR-08.Head"), FMath::Abs(PhysicsStepCm - DisplacementCm) <= HeadToleranceCm, FString::Printf(TEXT("the resimulation moved the body's physics state by %.3f cm in one step, the %.0f cm displacement expected"), PhysicsStepCm, DisplacementCm));

	/** Judged from the frame before the resimulation's step, so the move the displacement itself shows is left out. */
	double MaxShownStep = 0.0;
	int32 NumSmoothingFrames = 0;
	for (int32 PoseIndex = ResimIndex; PoseIndex < Poses.Num(); ++PoseIndex)
	{
		MaxShownStep = FMath::Max(MaxShownStep, FVector::Dist(Poses[PoseIndex].Position, Poses[PoseIndex - 1].Position));
		NumSmoothingFrames += Poses[PoseIndex].bIsErrorSmoothing ? 1 : 0;
	}
	const double EndDistanceCm = FVector::Dist(Poses.Last().Position, RestPosition);
	LogValue(TEXT("MaxShownStepCm"), MaxShownStep);
	LogValue(TEXT("SmoothingFrames"), NumSmoothingFrames);
	LogValue(TEXT("EndDistanceCm"), EndDistanceCm);
	Check(TEXT("ERR-08.1"), MaxShownStep <= MaxShownStepCm,
		FString::Printf(TEXT("the shown position moved %.3f cm between two frames from the resimulation on, while the physics state moved %.3f cm in one step; ceiling %.1f cm (an error offset was shown on %d frames)"), MaxShownStep, PhysicsStepCm, MaxShownStepCm, NumSmoothingFrames));
	Check(TEXT("ERR-08.2"), EndDistanceCm <= 0.1, FString::Printf(TEXT("1.5 s after the displacement the body is shown %.4f cm from where it rested, 0.1 cm at most expected"), EndDistanceCm));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
	RecorderHash.Add(NumSmoothingFrames);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
