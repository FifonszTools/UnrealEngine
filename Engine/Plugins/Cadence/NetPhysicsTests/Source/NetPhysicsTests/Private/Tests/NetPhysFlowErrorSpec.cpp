// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/SimCallbackInput.h"
#include "Chaos/SimCallbackObject.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Engine/World.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFlowLifted.h"
#include "NetPhysTestSpec.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private
{
	/** What the output callback of ERR-07 says of one physics step. */
	struct FNetPhysStepOutput : public Chaos::FSimCallbackOutput
	{
		int32 LocalFrame = 0;
		bool bIsResim = false;

		void Reset()
		{
			LocalFrame = 0;
			bIsResim = false;
		}
	};

	/** A consumer of the solver like any game system's: it writes one output on every step it is run on, resimulated or not. */
	class FNetPhysStepOutputCallback : public Chaos::TSimCallbackObject<Chaos::FSimCallbackNoInput, FNetPhysStepOutput, (Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::Rewind)>
	{
	private:
		virtual void OnPreSimulate_Internal() override
		{
			FNetPhysStepOutput& Output = GetProducerOutputData_Internal();
			Output.LocalFrame = static_cast<Chaos::FPBDRigidsSolver*>(GetSolver())->GetCurrentFrame();
			Output.bIsResim = GetSolver()->IsResimming();
		}
	};
}

/** Flow.Error: what the game thread shows of a body whose physics state a resimulation moved, and how the difference decays. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowErrorSpec, "Flow.Error", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	using FPoseSample = UE::NetPhysics::Tests::ErrorPoses::FPoseSample;
	using FOffsetSummary = UE::NetPhysics::Tests::ErrorPoses::FOffsetSummary;

	/** Sets the fixture up with one body in Resimulation mode; false when the fixture could not run the case. */
	bool SetUpOneBody(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, const UE::NetPhysics::Tests::FNetPhysBodyParams& BodyParams, UE::NetPhysics::Tests::FNetPhysBodyId& OutBody);
	/** Ticks NumFrames engine frames and appends what both clients show of the body after each. */
	void SamplePoses(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumFrames, TArray<FPoseSample>& OutSamples);
	FOffsetSummary SummarizeOffset(const TArray<FPoseSample>& Samples, bool bOwner, int32 FromIndex) const;
	/** The index of the first sample taken after the owner (or the observer) ran one more resimulation than at FromIndex; INDEX_NONE without one. */
	int32 FindResimSample(const TArray<FPoseSample>& Samples, bool bOwner, int32 FromIndex) const;
	UE::NetPhysics::Tests::FNetPhysBodyParams MakeRestingBodyParams();
	/** A body that drifts along X at a steady speed above the floor. */
	UE::NetPhysics::Tests::FNetPhysBodyParams MakeDriftingBodyParams(double Y, double SpeedCmPerSecond);
	/** Sets the fixture up with a floor and the bodies of Params; false when the fixture could not run the case. */
	bool SetUpBodies(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyParams> Params, TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& OutBodies);
	/** Ticks NumFrames engine frames and appends what the owner shows of each body after each, one row of poses per body. */
	void SampleOwnerPoses(TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyId> Bodies, int32 NumFrames, TArray<TArray<UE::NetPhysics::Tests::FNetPhysRenderedPose>>& OutPoses);
	FOffsetSummary SummarizePoses(const TArray<UE::NetPhysics::Tests::FNetPhysRenderedPose>& Poses, int32 FromIndex) const;

	/** ERR-01 and ERR-02a with the error correction duration set as given and judged against the expected one; ERR-01's control sets a duration of zero. */
	void RunHeadMovedByResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, float DurationSeconds, float ExpectedDurationSeconds);
	/** ERR-02d and ERR-02e: a body whose settings asset sets its own error correction time beside a plain body, with velocity correction as given. */
	void RunPerActorOverride(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, bool bVelocityCorrection);
	/** The offsets two bodies show four ticks into the decay, one corrected against its motion and one along it, with the directional decay multiplier as given. */
	bool MeasureDirectionalDecay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, float Multiplier, double& OutOffsetAlongMotionCm, double& OutOffsetAgainstMotionCm);
	/** ERR-03b for one value of the desync time: a body drifting at 1000 cm/s corrected by 400 cm. */
	FOffsetSummary RunCorrectionOfFastBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, float DesyncTimeSeconds);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double DisplacementCm = 50.0;
	/** The engine's default error correction time. */
	static constexpr float DefaultDurationSeconds = 0.3f;
	/** The largest move per frame of the shown position while a 50 cm offset decays over 0.3 s: 7.14 cm in the first clean run, times 1.5. */
	static constexpr double MaxRenderedStepCm = 10.7;
	static constexpr double OffsetToleranceCm = 0.5;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowErrorSpec)

void FNetPhysFlowErrorSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ERR-01 A resim moves the head"), [this, Context]()
		{
			RunHeadMovedByResim(Context, TEXT("ERR-01"), DefaultDurationSeconds, DefaultDurationSeconds);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("ERR-01"), { TEXT("ERR-01.1"), TEXT("ERR-01.2"), TEXT("ERR-01.3"), TEXT("ERR-01.4") }, [this, Context]()
		{
			RunHeadMovedByResim(Context, TEXT("ERR-01"), /*DurationSeconds*/ 0.0f, DefaultDurationSeconds);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-02a Linear decay over a longer time"), [this, Context]()
		{
			RunHeadMovedByResim(Context, TEXT("ERR-02a"), /*DurationSeconds*/ 0.6f, /*ExpectedDurationSeconds*/ 0.6f);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-02b Exponential decay and its minimum threshold"), [this, Context]()
		{
			/** A half-life of three ticks, and an offset that is dropped once it is under 2 cm: the threshold is a squared length. */
			const float HalfLifeSeconds = 0.1f;
			const double MinimumOffsetCm = 2.0;
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.CVars.Add({ TEXT("p.RenderInterp.ApplyExponentialDecay"), TEXT("1") });
			Options.CVars.Add({ TEXT("p.RenderInterp.ExponentialDecayLinearHalfLife"), FString::SanitizeFloat(HalfLifeSeconds) });
			Options.CVars.Add({ TEXT("p.RenderInterp.MinimumLinearThreshold"), FString::SanitizeFloat(MinimumOffsetCm * MinimumOffsetCm) });
			FNetPhysBodyId Body;
			if (!SetUpOneBody(Options, MakeRestingBodyParams(), Body))
			{
				return;
			}
			TArray<FPoseSample> Samples;
			SamplePoses(Body, 5, Samples);
			const int32 DisplaceIndex = Samples.Num() - 1;
			const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
			Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
			SamplePoses(Body, 60, Samples);
			const FOffsetSummary Offset = SummarizeOffset(Samples, /*bOwner*/ true, DisplaceIndex);
			if (!Check(TEXT("ERR-02b.Offset"), Offset.FirstSmoothingIndex != INDEX_NONE && FMath::Abs(Offset.FirstOffset.X - DisplacementCm) <= OffsetToleranceCm, FString::Printf(TEXT("the correction left an offset that starts at %.3f cm (the %.0f cm displacement expected)"), Offset.FirstOffset.X, DisplacementCm)))
			{
				return;
			}
			const int32 NumSmoothingFrames = Offset.LastSmoothingIndex - Offset.FirstSmoothingIndex + 1;
			const double ExpectedRatio = FMath::Pow(0.5, static_cast<double>(Fixture.GetStepSeconds()) / static_cast<double>(HalfLifeSeconds));
			double MaxRatioDeviation = 0.0;
			for (int32 SampleIndex = Offset.FirstSmoothingIndex; SampleIndex <= Offset.LastSmoothingIndex; ++SampleIndex)
			{
				const FNetPhysRenderedPose& Pose = Samples[SampleIndex].Owner;
				MaxRatioDeviation = FMath::Max(MaxRatioDeviation, FMath::Abs(Pose.ErrorOffsetAtTickEnd.X / Pose.ErrorOffsetAtTickStart.X - ExpectedRatio));
			}
			LogValue(TEXT("SmoothingFrames"), NumSmoothingFrames);
			LogValue(TEXT("MaxRatioDeviation"), MaxRatioDeviation);
			Check(TEXT("ERR-02b.1"), MaxRatioDeviation <= 0.005, FString::Printf(TEXT("on each of its %d ticks the offset shrank to a share of itself at most %.5f from %.4f, the share a half-life of %.1f s gives per tick"), NumSmoothingFrames, MaxRatioDeviation, ExpectedRatio, HalfLifeSeconds));

			/** The offset is dropped on the first tick that starts under the minimum. */
			const double LastShownCm = Samples[Offset.LastSmoothingIndex].Owner.ErrorOffsetAtTickEnd.X;
			const int32 ExpectedFrames = FMath::CeilToInt32(FMath::Loge(MinimumOffsetCm / DisplacementCm) / FMath::Loge(ExpectedRatio));
			LogValue(TEXT("LastShownOffsetCm"), LastShownCm);
			Check(TEXT("ERR-02b.2"), LastShownCm > MinimumOffsetCm && NumSmoothingFrames >= ExpectedFrames - 1 && NumSmoothingFrames <= ExpectedFrames + 1 && Samples.Last().Owner.ErrorOffsetAtTickEnd.IsZero(),
				FString::Printf(TEXT("the offset was shown on %d frames and last at %.3f cm, then dropped (about %d frames expected for a minimum of %.1f cm, and nothing left at the end)"), NumSmoothingFrames, LastShownCm, ExpectedFrames, MinimumOffsetCm));
			Fixture.GetRecorder().AddRowsToHash(RecorderHash, DisplaceFrame);
			RecorderHash.Add(NumSmoothingFrames);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-02d Per-actor override of the error correction time"), [this, Context]()
		{
			RunPerActorOverride(Context, TEXT("ERR-02d"), /*bVelocityCorrection*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-02e Per-actor override with velocity correction"), [this, Context]()
		{
			RunPerActorOverride(Context, TEXT("ERR-02e"), /*bVelocityCorrection*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-02g Directional decay multiplier"), [this, Context]()
		{
			double PlainAlongCm = 0.0;
			double PlainAgainstCm = 0.0;
			double DecayedAlongCm = 0.0;
			double DecayedAgainstCm = 0.0;
			const float Multiplier = 0.5f;
			if (!MeasureDirectionalDecay(Context, 0.0f, PlainAlongCm, PlainAgainstCm))
			{
				return;
			}
			Fixture.TearDown();
			if (!MeasureDirectionalDecay(Context, Multiplier, DecayedAlongCm, DecayedAgainstCm))
			{
				return;
			}
			LogValue(TEXT("OffsetAlongMotionCm.Plain"), PlainAlongCm);
			LogValue(TEXT("OffsetAlongMotionCm.Decayed"), DecayedAlongCm);
			LogValue(TEXT("OffsetAgainstMotionCm.Plain"), PlainAgainstCm);
			LogValue(TEXT("OffsetAgainstMotionCm.Decayed"), DecayedAgainstCm);
			/** Four ticks of 100 cm/s motion are 13 cm, of which the multiplier takes half off an offset that points along the motion. */
			Check(TEXT("ERR-02g.1"), FMath::Abs(PlainAlongCm) - FMath::Abs(DecayedAlongCm) >= 4.0,
				FString::Printf(TEXT("four ticks into the decay the offset that points along the body's motion is %.3f cm with a multiplier of %.1f and %.3f cm without (at least 4 cm less expected with it)"), DecayedAlongCm, Multiplier, PlainAlongCm));
			Check(TEXT("ERR-02g.2"), FMath::Abs(PlainAgainstCm - DecayedAgainstCm) <= 0.1,
				FString::Printf(TEXT("the offset that points against the body's motion is %.3f cm with the multiplier and %.3f cm without (the same expected: the multiplier only takes from an offset the motion points along)"), DecayedAgainstCm, PlainAgainstCm));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-03a Head moved beyond the snap distance.ByBehaviour"), [this, Context]()
		{
			/** One body is corrected by more than p.RenderInterp.MaximumErrorCorrectionBeforeSnapping, which is 250 cm, and one by less. */
			const double BeyondCm = 300.0;
			const double WithinCm = 200.0;
			FNetPhysBodyParams BeyondParams = MakeRestingBodyParams();
			BeyondParams.Location.Y = -1000.0;
			FNetPhysBodyParams WithinParams = MakeRestingBodyParams();
			WithinParams.Location.Y = 1000.0;
			const FNetPhysBodyParams Params[] = { BeyondParams, WithinParams };
			TArray<FNetPhysBodyId> Bodies;
			if (!SetUpBodies(MakeFixtureOptions(Context), Params, Bodies))
			{
				return;
			}
			TArray<TArray<FNetPhysRenderedPose>> Poses;
			SampleOwnerPoses(Bodies, 5, Poses);
			const int32 DisplaceIndex = Poses[0].Num() - 1;
			const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
			Fixture.DisplaceOnClient(Bodies[0], OwnerClient, FVector(BeyondCm, 0.0, 0.0));
			Fixture.DisplaceOnClient(Bodies[1], OwnerClient, FVector(WithinCm, 0.0, 0.0));
			SampleOwnerPoses(Bodies, 60, Poses);

			/** From four frames after the displacement, so the move the displacement itself shows is left out. */
			const FOffsetSummary Beyond = SummarizePoses(Poses[0], DisplaceIndex + 5);
			const FOffsetSummary Within = SummarizePoses(Poses[1], DisplaceIndex + 5);
			const double BeyondEndCm = FVector::Dist(Poses[0].Last().Position, Poses[0][DisplaceIndex].Position);
			const double WithinEndCm = FVector::Dist(Poses[1].Last().Position, Poses[1][DisplaceIndex].Position);
			LogValue(TEXT("MaxRenderedStepCm.Beyond"), Beyond.MaxRenderedStepCm);
			LogValue(TEXT("MaxOffsetCm.Beyond"), Beyond.MaxOffsetCm);
			LogValue(TEXT("MaxRenderedStepCm.Within"), Within.MaxRenderedStepCm);
			LogValue(TEXT("FirstOffsetCm.Within"), Within.FirstOffset.X);
			Check(TEXT("ERR-03a.1"), Beyond.MaxRenderedStepCm >= BeyondCm / 2.0 && BeyondEndCm <= 0.1,
				FString::Printf(TEXT("corrected by %.0f cm, beyond the snap distance, the shown position moved up to %.3f cm between two frames (a snap expected: at least half the correction in one frame) and ends %.4f cm from where the body rests"), BeyondCm, Beyond.MaxRenderedStepCm, BeyondEndCm));
			/** Characterization: an error beyond the limit is dropped whole, not clamped to the limit. */
			Check(TEXT("ERR-03a.2"), Beyond.FirstSmoothingIndex == INDEX_NONE && Beyond.MaxOffsetCm == 0.0,
				FString::Printf(TEXT("the body corrected beyond the snap distance shows an offset of at most %.3f cm (pinned: none, the error is dropped and not clamped)"), Beyond.MaxOffsetCm));
			Check(TEXT("ERR-03a.3"), FMath::Abs(Within.FirstOffset.X - WithinCm) <= OffsetToleranceCm && Within.MaxRenderedStepCm <= WithinCm / 4.0 && WithinEndCm <= 0.1,
				FString::Printf(TEXT("corrected by %.0f cm, within the snap distance, the offset starts at %.3f cm, the shown position moved at most %.3f cm between two frames (under %.0f cm expected) and ends %.4f cm from where the body rests"), WithinCm, Within.FirstOffset.X, Within.MaxRenderedStepCm, WithinCm / 4.0, WithinEndCm));
			Fixture.GetRecorder().AddRowsToHash(RecorderHash, DisplaceFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-03b Head moved beyond the velocity-scaled snap limit.ByBehaviour"), [this, Context]()
		{
			/** At 1000 cm/s the default desync time of 0.6 s allows 600 cm, a desync time of 0.2 s only the 250 cm of the distance limit. */
			const FOffsetSummary Allowed = RunCorrectionOfFastBody(Context, 0.6f);
			Fixture.TearDown();
			const FOffsetSummary Refused = RunCorrectionOfFastBody(Context, 0.2f);
			LogValue(TEXT("FirstOffsetCm.Allowed"), Allowed.FirstOffset.Y);
			LogValue(TEXT("MaxOffsetCm.Refused"), Refused.MaxOffsetCm);
			Check(TEXT("ERR-03b.1"), Allowed.FirstSmoothingIndex != INDEX_NONE && FMath::Abs(Allowed.FirstOffset.Y - 400.0) <= OffsetToleranceCm,
				FString::Printf(TEXT("a body at 1000 cm/s corrected by 400 cm with a desync time of 0.6 s shows an offset that starts at %.3f cm (the 400 cm expected: under 1000 cm/s times 0.6 s)"), Allowed.FirstOffset.Y));
			Check(TEXT("ERR-03b.2"), Refused.FirstSmoothingIndex == INDEX_NONE && Refused.MaxOffsetCm == 0.0,
				FString::Printf(TEXT("the same correction with a desync time of 0.2 s shows an offset of at most %.3f cm (none expected: over both 1000 cm/s times 0.2 s and the 250 cm distance limit)"), Refused.MaxOffsetCm));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-04 Two resims before the first offset is consumed"), [this, Context]()
		{
			/** Any step of a frame may resimulate, and the owner runs three steps per frame: two resimulations fit between two reads of the game thread. */
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.CVars.Add({ TEXT("p.Resim.ResimulateOnSpecifiedStep"), TEXT("0") });
			FNetPhysBodyId Body;
			if (!SetUpOneBody(Options, MakeRestingBodyParams(), Body))
			{
				return;
			}
			FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const UWorld* OwnerWorldObject = Fixture.GetClientWorld(OwnerClient);
			Fixture.SetFrameSeconds(OwnerWorld, 3.0f * Fixture.GetStepSeconds());
			Fixture.SetTickCadence(OwnerWorld, 1, 3);
			Fixture.TickPhysicsFrames(90);
			/** Stop right after an owner tick, so the script's frames are the first two steps of its next one. */
			int32 SolverFrame = FNetPhysFixture::GetSolverFrame(OwnerWorldObject);
			for (int32 FrameIndex = 0; FrameIndex < 6 && FNetPhysFixture::GetSolverFrame(OwnerWorldObject) == SolverFrame; ++FrameIndex)
			{
				Fixture.TickFrames(1);
			}
			FNetPhysRenderedPose RestPose;
			Fixture.GetHost().GetRenderedPose(Body, OwnerWorld, RestPose);

			const int32 FirstFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
			const FVector FirstError(40.0, 0.0, 0.0);
			const FVector SecondError(0.0, 20.0, 0.0);
			FNetPhysScriptedAction First;
			First.WorldIndex = OwnerWorld;
			First.BodyIndex = Body.Index;
			First.ServerFrame = FirstFrame;
			First.Displacement = FirstError;
			First.RequestResimFromServerFrame = FirstFrame - 16;
			Recorder.AddScriptedAction(First);
			FNetPhysScriptedAction Second = First;
			Second.ServerFrame = FirstFrame + 1;
			Second.Displacement = SecondError;
			Second.RequestResimFromServerFrame = FirstFrame - 15;
			Recorder.AddScriptedAction(Second);

			const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
			const int32 FirstStepOfDispatch = FNetPhysFixture::GetSolverFrame(OwnerWorldObject);
			TArray<FNetPhysRenderedPose> Poses;
			int32 NumResimsInOneFrame = 0;
			for (int32 FrameIndex = 0; FrameIndex < 60; ++FrameIndex)
			{
				const int32 NumResimsAtStart = Recorder.NumResims(OwnerWorld);
				Fixture.TickFrames(1);
				NumResimsInOneFrame = FMath::Max(NumResimsInOneFrame, Recorder.NumResims(OwnerWorld) - NumResimsAtStart);
				FNetPhysRenderedPose Pose;
				Fixture.GetHost().GetRenderedPose(Body, OwnerWorld, Pose);
				Poses.Add(Pose);
			}
			const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
			const FNetPhysResimRow FirstResim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
			const FNetPhysResimRow SecondResim = Recorder.GetResim(OwnerWorld, NumResimsBefore + 1);
			LogValue(TEXT("Resims"), NumResims);
			LogValue(TEXT("FirstHeadStep"), FirstResim.HeadLocalFrame - FirstStepOfDispatch);
			LogValue(TEXT("SecondHeadStep"), SecondResim.HeadLocalFrame - FirstStepOfDispatch);
			if (!Check(TEXT("ERR-04.Scenario"), NumResims == 2 && NumResimsInOneFrame == 2,
				FString::Printf(TEXT("the script gave %d resimulations (two expected), at most %d of them inside one owner frame (two expected), before steps %d and %d of that frame"), NumResims, NumResimsInOneFrame, FirstResim.HeadLocalFrame - FirstStepOfDispatch, SecondResim.HeadLocalFrame - FirstStepOfDispatch)))
			{
				return;
			}

			/** Neither correction is lost: the offset starts with the first one in full and shows the second one in full, with it or after it. */
			const FOffsetSummary Offset = SummarizePoses(Poses, 0);
			double MaxOffsetAlongSecondCm = 0.0;
			int32 FirstPoseWithSecond = INDEX_NONE;
			for (int32 PoseIndex = 0; PoseIndex < Poses.Num(); ++PoseIndex)
			{
				const double AlongSecondCm = Poses[PoseIndex].ErrorOffsetAtTickStart.Y;
				if (FirstPoseWithSecond == INDEX_NONE && AlongSecondCm > 1.0)
				{
					FirstPoseWithSecond = PoseIndex;
				}
				MaxOffsetAlongSecondCm = FMath::Max(MaxOffsetAlongSecondCm, AlongSecondCm);
			}
			LogValue(TEXT("FirstOffsetX"), Offset.FirstOffset.X);
			LogValue(TEXT("FirstOffsetY"), Offset.FirstOffset.Y);
			LogValue(TEXT("MaxOffsetY"), MaxOffsetAlongSecondCm);
			LogValue(TEXT("FramesFromFirstOffsetToSecond"), FirstPoseWithSecond == INDEX_NONE ? -1 : FirstPoseWithSecond - Offset.FirstSmoothingIndex);
			Check(TEXT("ERR-04.1"), Offset.FirstSmoothingIndex != INDEX_NONE && FMath::Abs(Offset.FirstOffset.X - FirstError.X) <= OffsetToleranceCm && FMath::Abs(MaxOffsetAlongSecondCm - SecondError.Y) <= OffsetToleranceCm,
				FString::Printf(TEXT("after a correction of (%.0f, %.0f) cm and then one of (%.0f, %.0f) cm in the same owner frame the offset starts at (%.3f, %.3f) cm and reaches %.3f cm along Y (both corrections expected in full: %.0f cm along X at the start, %.0f cm along Y)"),
					FirstError.X, FirstError.Y, SecondError.X, SecondError.Y, Offset.FirstOffset.X, Offset.FirstOffset.Y, MaxOffsetAlongSecondCm, FirstError.X, SecondError.Y));
			const double EndDistanceCm = FVector::Dist(Poses.Last().Position, RestPose.Position);
			Check(TEXT("ERR-04.2"), EndDistanceCm <= 0.1, FString::Printf(TEXT("at the end the body is shown %.4f cm from where it rests"), EndDistanceCm));
			Recorder.AddRowsToHash(RecorderHash, FirstFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-05b A resim onto server states that changes nothing"), [this, Context]()
		{
			FNetPhysBodyId Body;
			if (!SetUpOneBody(MakeFixtureOptions(Context), MakeRestingBodyParams(), Body))
			{
				return;
			}
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			TArray<FPoseSample> Samples;
			SamplePoses(Body, 5, Samples);
			const int32 NumBefore = Samples.Num();
			const FVector RestPosition = Samples.Last().Owner.Position;
			const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);

			/** Deep enough to start on frames the owner has server states for, which the resimulation puts the body on. */
			Fixture.RequestResim(Body, OwnerClient, 14);
			SamplePoses(Body, 30, Samples);
			const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
			const FNetPhysResimRow Resim = Fixture.GetRecorder().GetResim(OwnerWorld, NumResimsBefore);
			LogValue(TEXT("ResimSteps"), Resim.NumSteps);
			Check(TEXT("ERR-05b.1"), NumResims == 1 && Resim.NumSteps >= 12, FString::Printf(TEXT("the owner ran %d resimulations of the resting body when asked for one (one expected), the first of %d steps (at least 12 expected)"), NumResims, Resim.NumSteps));

			const FOffsetSummary Offset = SummarizeOffset(Samples, /*bOwner*/ true, NumBefore);
			double MaxMoveCm = 0.0;
			for (int32 SampleIndex = NumBefore; SampleIndex < Samples.Num(); ++SampleIndex)
			{
				MaxMoveCm = FMath::Max(MaxMoveCm, FVector::Dist(Samples[SampleIndex].Owner.Position, RestPosition));
			}
			LogValue(TEXT("MaxOffsetCm"), Offset.MaxOffsetCm);
			LogValue(TEXT("MaxRenderedMoveCm"), MaxMoveCm);
			Check(TEXT("ERR-05b.2"), Offset.FirstSmoothingIndex == INDEX_NONE && Offset.MaxOffsetCm == 0.0 && MaxMoveCm <= 0.1,
				FString::Printf(TEXT("a resimulation of a body that agrees with the server left an error offset of at most %.3f cm on the owner (none expected) and the body was shown at most %.4f cm from where it rests (0.1 cm allowed)"), Offset.MaxOffsetCm, MaxMoveCm));
			Fixture.GetRecorder().AddRowsToHash(RecorderHash, Resim.StartServerFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-07 Consumer outputs across a resim"), [this, Context]()
		{
			FNetPhysBodyId Body;
			if (!SetUpOneBody(MakeFixtureOptions(Context), MakeRestingBodyParams(), Body))
			{
				return;
			}
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			UWorld* OwnerWorldObject = Fixture.GetClientWorld(OwnerClient);
			FPhysScene* PhysScene = OwnerWorldObject ? OwnerWorldObject->GetPhysicsScene() : nullptr;
			Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr;
			if (!Check(TEXT("Setup.Solver"), Solver != nullptr, TEXT("the owner world has a physics solver")))
			{
				return;
			}
			UE::NetPhysics::Tests::Private::FNetPhysStepOutputCallback* Callback = Solver->CreateAndRegisterSimCallbackObject_External<UE::NetPhysics::Tests::Private::FNetPhysStepOutputCallback>();
			Fixture.TickFrames(10);
			while (Callback->PopFutureOutputData_External())
			{
			}

			/** One engine frame is one physics step here: the game thread should get one output per frame, each of a later step than the one before. */
			const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
			const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
			Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
			constexpr int32 NumFrames = 40;
			int32 NumOutputs = 0;
			int32 NumResimOutputs = 0;
			int32 NumReplayedFrames = 0;
			int32 MaxOutputsInOneFrame = 0;
			int32 LatestLocalFrame = INDEX_NONE;
			for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
			{
				Fixture.TickFrames(1);
				int32 NumOutputsThisFrame = 0;
				while (Chaos::TSimCallbackOutputHandle<UE::NetPhysics::Tests::Private::FNetPhysStepOutput> Output = Callback->PopFutureOutputData_External())
				{
					++NumOutputsThisFrame;
					NumResimOutputs += Output->bIsResim ? 1 : 0;
					NumReplayedFrames += Output->LocalFrame <= LatestLocalFrame ? 1 : 0;
					LatestLocalFrame = FMath::Max(LatestLocalFrame, Output->LocalFrame);
				}
				NumOutputs += NumOutputsThisFrame;
				MaxOutputsInOneFrame = FMath::Max(MaxOutputsInOneFrame, NumOutputsThisFrame);
			}
			const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
			Solver->UnregisterAndFreeSimCallbackObject_External(Callback);
			LogValue(TEXT("Outputs"), NumOutputs);
			LogValue(TEXT("ResimOutputs"), NumResimOutputs);
			LogValue(TEXT("ReplayedFrames"), NumReplayedFrames);
			LogValue(TEXT("MaxOutputsInOneFrame"), MaxOutputsInOneFrame);
			Check(TEXT("ERR-07.Resim"), NumResims == 1, FString::Printf(TEXT("the displacement was corrected by %d resimulations (one expected)"), NumResims));
			Check(TEXT("ERR-07.1"), NumOutputs == NumFrames && MaxOutputsInOneFrame == 1,
				FString::Printf(TEXT("over %d frames with one resimulation the game thread got %d outputs of a step callback, up to %d in one frame (one per frame expected, not one per resimulated step)"), NumFrames, NumOutputs, MaxOutputsInOneFrame));
			Check(TEXT("ERR-07.2"), NumResimOutputs == 0 && NumReplayedFrames == 0,
				FString::Printf(TEXT("%d of the outputs were written on a resimulated step and %d were of a step no later than one already delivered (none of either expected)"), NumResimOutputs, NumReplayedFrames));
			Fixture.GetRecorder().AddRowsToHash(RecorderHash, DisplaceFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-05 A resim that changes nothing"), [this, Context]()
		{
			FNetPhysBodyId Body;
			if (!SetUpOneBody(MakeFixtureOptions(Context), MakeRestingBodyParams(), Body))
			{
				return;
			}
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			TArray<FPoseSample> Samples;
			SamplePoses(Body, 5, Samples);
			const int32 NumBefore = Samples.Num();
			const FVector RestPosition = Samples.Last().Owner.Position;
			const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);

			Fixture.RequestResim(Body, OwnerClient, 8);
			SamplePoses(Body, 30, Samples);

			const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
			const FNetPhysResimRow Resim = Fixture.GetRecorder().GetResim(OwnerWorld, NumResimsBefore);
			LogValue(TEXT("ResimSteps"), Resim.NumSteps);
			Check(TEXT("ERR-05.1"), NumResims == 1 && Resim.NumSteps >= 1, FString::Printf(TEXT("the owner ran %d resimulations of the resting body when asked for one (one expected), the first of %d steps"), NumResims, Resim.NumSteps));

			const FOffsetSummary Offset = SummarizeOffset(Samples, /*bOwner*/ true, NumBefore);
			LogValue(TEXT("MaxOffsetCm"), Offset.MaxOffsetCm);
			Check(TEXT("ERR-05.2"), Offset.FirstSmoothingIndex == INDEX_NONE && Offset.MaxOffsetCm == 0.0, FString::Printf(TEXT("a resimulation that moved nothing left an error offset of at most %.3f cm on the owner (none expected; first shown on sample %d)"), Offset.MaxOffsetCm, Offset.FirstSmoothingIndex));

			double MaxMoveCm = 0.0;
			for (int32 SampleIndex = NumBefore; SampleIndex < Samples.Num(); ++SampleIndex)
			{
				MaxMoveCm = FMath::Max(MaxMoveCm, FVector::Dist(Samples[SampleIndex].Owner.Position, RestPosition));
			}
			LogValue(TEXT("MaxRenderedMoveCm"), MaxMoveCm);
			Check(TEXT("ERR-05.3"), MaxMoveCm <= 0.1, FString::Printf(TEXT("the owner showed the resting body at most %.4f cm from where it rests across the resimulation (0.1 cm allowed)"), MaxMoveCm));

			Fixture.GetRecorder().AddRowsToHash(RecorderHash, Resim.StartServerFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ERR-06a Owner and observer"), [this, Context]()
		{
			FNetPhysBodyId Body;
			if (!SetUpOneBody(MakeFixtureOptions(Context), MakeRestingBodyParams(), Body))
			{
				return;
			}
			TArray<FPoseSample> Samples;
			SamplePoses(Body, 5, Samples);
			const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

			const int32 OwnerPhaseIndex = Samples.Num();
			Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
			SamplePoses(Body, 45, Samples);
			const int32 ObserverPhaseIndex = Samples.Num();
			const FOffsetSummary OwnerInOwnerPhase = SummarizeOffset(Samples, /*bOwner*/ true, OwnerPhaseIndex);
			const FOffsetSummary ObserverInOwnerPhase = SummarizeOffset(Samples, /*bOwner*/ false, OwnerPhaseIndex);
			Check(TEXT("ERR-06a.1"), FMath::Abs(OwnerInOwnerPhase.FirstOffset.X - DisplacementCm) <= OffsetToleranceCm && ObserverInOwnerPhase.FirstSmoothingIndex == INDEX_NONE && ObserverInOwnerPhase.MaxOffsetCm == 0.0,
				FString::Printf(TEXT("after the owner alone was corrected by %.0f cm the owner's offset starts at %.3f cm along X (the correction expected) and the observer's largest offset is %.3f cm (none expected)"), DisplacementCm, OwnerInOwnerPhase.FirstOffset.X, ObserverInOwnerPhase.MaxOffsetCm));

			const double ObserverDisplacementCm = -30.0;
			Fixture.DisplaceOnClient(Body, ObserverClient, FVector(0.0, ObserverDisplacementCm, 0.0));
			SamplePoses(Body, 45, Samples);
			const FOffsetSummary OwnerInObserverPhase = SummarizeOffset(Samples, /*bOwner*/ true, ObserverPhaseIndex);
			const FOffsetSummary ObserverInObserverPhase = SummarizeOffset(Samples, /*bOwner*/ false, ObserverPhaseIndex);
			Check(TEXT("ERR-06a.2"), FMath::Abs(ObserverInObserverPhase.FirstOffset.Y - ObserverDisplacementCm) <= OffsetToleranceCm && OwnerInObserverPhase.FirstSmoothingIndex == INDEX_NONE && OwnerInObserverPhase.MaxOffsetCm == 0.0,
				FString::Printf(TEXT("after the observer alone was corrected by %.0f cm the observer's offset starts at %.3f cm along Y (the correction expected) and the owner's largest offset is %.3f cm (none expected)"), ObserverDisplacementCm, ObserverInObserverPhase.FirstOffset.Y, OwnerInObserverPhase.MaxOffsetCm));

			Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame);
		}, ENetPhysHostCapability::Body);
	});
}

UE::NetPhysics::Tests::FNetPhysBodyParams FNetPhysFlowErrorSpec::MakeRestingBodyParams()
{
	UE::NetPhysics::Tests::FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Fixture.HasHost() ? Fixture.GetHost().GetBodyHalfHeight() + 1.0 : 51.0);
	return BodyParams;
}

bool FNetPhysFlowErrorSpec::SetUpOneBody(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, const UE::NetPhysics::Tests::FNetPhysBodyParams& BodyParams, UE::NetPhysics::Tests::FNetPhysBodyId& OutBody)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	OutBody = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	return Fixture.TickPhysicsFrames(45);
}

void FNetPhysFlowErrorSpec::SamplePoses(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumFrames, TArray<FPoseSample>& OutSamples)
{
	using namespace UE::NetPhysics::Tests;

	ErrorPoses::SamplePoses(Fixture, Body, FNetPhysFixture::GetClientWorldIndex(OwnerClient), FNetPhysFixture::GetClientWorldIndex(ObserverClient), NumFrames, OutSamples);
}

FNetPhysFlowErrorSpec::FOffsetSummary FNetPhysFlowErrorSpec::SummarizeOffset(const TArray<FPoseSample>& Samples, bool bOwner, int32 FromIndex) const
{
	return UE::NetPhysics::Tests::ErrorPoses::SummarizeOffset(Samples, bOwner, FromIndex);
}

UE::NetPhysics::Tests::FNetPhysBodyParams FNetPhysFlowErrorSpec::MakeDriftingBodyParams(double Y, double SpeedCmPerSecond)
{
	UE::NetPhysics::Tests::FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(-2000.0, Y, 300.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	BodyParams.LinearVelocity = FVector(SpeedCmPerSecond, 0.0, 0.0);
	return BodyParams;
}

bool FNetPhysFlowErrorSpec::SetUpBodies(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyParams> Params, TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& OutBodies)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	for (int32 ParamsIndex = 0; ParamsIndex < Params.Num(); ++ParamsIndex)
	{
		OutBodies.Add(Host.SpawnBody(Params[ParamsIndex]));
	}
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	return Fixture.TickPhysicsFrames(45);
}

void FNetPhysFlowErrorSpec::SampleOwnerPoses(TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyId> Bodies, int32 NumFrames, TArray<TArray<UE::NetPhysics::Tests::FNetPhysRenderedPose>>& OutPoses)
{
	using namespace UE::NetPhysics::Tests;

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	OutPoses.SetNum(Bodies.Num());
	for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
	{
		Fixture.TickFrames(1);
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			FNetPhysRenderedPose Pose;
			Fixture.GetHost().GetRenderedPose(Bodies[BodyIndex], OwnerWorld, Pose);
			OutPoses[BodyIndex].Add(Pose);
		}
	}
}

FNetPhysFlowErrorSpec::FOffsetSummary FNetPhysFlowErrorSpec::SummarizePoses(const TArray<UE::NetPhysics::Tests::FNetPhysRenderedPose>& Poses, int32 FromIndex) const
{
	FOffsetSummary Summary;
	for (int32 PoseIndex = FMath::Max(FromIndex, 0); PoseIndex < Poses.Num(); ++PoseIndex)
	{
		const UE::NetPhysics::Tests::FNetPhysRenderedPose& Pose = Poses[PoseIndex];
		if (Pose.bIsErrorSmoothing)
		{
			if (Summary.FirstSmoothingIndex == INDEX_NONE)
			{
				Summary.FirstSmoothingIndex = PoseIndex;
				Summary.FirstOffset = Pose.ErrorOffsetAtTickStart;
			}
			Summary.LastSmoothingIndex = PoseIndex;
		}
		Summary.MaxOffsetCm = FMath::Max3(Summary.MaxOffsetCm, Pose.ErrorOffsetAtTickStart.Size(), Pose.ErrorOffsetAtTickEnd.Size());
		if (PoseIndex > 0)
		{
			Summary.MaxRenderedStepCm = FMath::Max(Summary.MaxRenderedStepCm, FVector::Dist(Pose.Position, Poses[PoseIndex - 1].Position));
		}
	}
	return Summary;
}

void FNetPhysFlowErrorSpec::RunPerActorOverride(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, bool bVelocityCorrection)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.RenderInterp.ErrorVelocityCorrection"), bVelocityCorrection ? TEXT("1") : TEXT("0") });
	const float OverrideDurationSeconds = 0.6f;
	FNetPhysBodyParams OverrideParams = MakeRestingBodyParams();
	OverrideParams.Location.Y = -600.0;
	OverrideParams.bHasSettings = true;
	OverrideParams.Settings.bOverrideResimErrorInterpolationSettings = true;
	OverrideParams.Settings.ResimErrorCorrectionDuration = OverrideDurationSeconds;
	FNetPhysBodyParams PlainParams = MakeRestingBodyParams();
	PlainParams.Location.Y = 600.0;
	const FNetPhysBodyParams Params[] = { OverrideParams, PlainParams };
	TArray<FNetPhysBodyId> Bodies;
	if (!SetUpBodies(Options, Params, Bodies))
	{
		return;
	}
	TArray<TArray<FNetPhysRenderedPose>> Poses;
	SampleOwnerPoses(Bodies, 5, Poses);
	const int32 DisplaceIndex = Poses[0].Num() - 1;
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	Fixture.DisplaceOnClient(Bodies[0], OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.DisplaceOnClient(Bodies[1], OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	SampleOwnerPoses(Bodies, 70, Poses);

	const FOffsetSummary Override = SummarizePoses(Poses[0], DisplaceIndex);
	const FOffsetSummary Plain = SummarizePoses(Poses[1], DisplaceIndex);
	const int32 NumOverrideFrames = Override.FirstSmoothingIndex == INDEX_NONE ? 0 : Override.LastSmoothingIndex - Override.FirstSmoothingIndex + 1;
	const int32 NumPlainFrames = Plain.FirstSmoothingIndex == INDEX_NONE ? 0 : Plain.LastSmoothingIndex - Plain.FirstSmoothingIndex + 1;
	const int32 OverrideTicks = FMath::RoundToInt32(OverrideDurationSeconds / Fixture.GetStepSeconds());
	const int32 DefaultTicks = FMath::RoundToInt32(DefaultDurationSeconds / Fixture.GetStepSeconds());
	LogValue(TEXT("SmoothingFrames.Override"), NumOverrideFrames);
	LogValue(TEXT("SmoothingFrames.Plain"), NumPlainFrames);
	Check(*FString::Printf(TEXT("%s.Plain"), IdPrefix), NumPlainFrames == DefaultTicks,
		FString::Printf(TEXT("the body without settings shows its offset on %d frames (%d expected for the console variable's %.1f s)"), NumPlainFrames, DefaultTicks, DefaultDurationSeconds));
	if (!bVelocityCorrection)
	{
		Check(*FString::Printf(TEXT("%s.1"), IdPrefix), NumOverrideFrames == OverrideTicks,
			FString::Printf(TEXT("the body whose settings asset sets an error correction time of %.1f s shows its offset on %d frames (%d expected)"), OverrideDurationSeconds, NumOverrideFrames, OverrideTicks));
	}
	else
	{
		/** Characterization: with p.RenderInterp.ErrorVelocityCorrection on, the first error replaces the object that holds the per-actor settings, so the console variable's time applies. */
		Check(*FString::Printf(TEXT("%s.1"), IdPrefix), NumOverrideFrames == DefaultTicks,
			FString::Printf(TEXT("with velocity correction on, the body whose settings asset sets %.1f s shows its offset on %d frames (pinned: %d, the console variable's %.1f s, the override is lost)"), OverrideDurationSeconds, NumOverrideFrames, DefaultTicks, DefaultDurationSeconds));
	}
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, DisplaceFrame);
	RecorderHash.Add(NumOverrideFrames);
	RecorderHash.Add(NumPlainFrames);
}

bool FNetPhysFlowErrorSpec::MeasureDirectionalDecay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, float Multiplier, double& OutOffsetAlongMotionCm, double& OutOffsetAgainstMotionCm)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.RenderInterp.DirectionalDecayMultiplier"), FString::SanitizeFloat(Multiplier) });
	const FNetPhysBodyParams Params[] = { MakeDriftingBodyParams(-600.0, 100.0), MakeDriftingBodyParams(600.0, 100.0) };
	TArray<FNetPhysBodyId> Bodies;
	if (!SetUpBodies(Options, Params, Bodies))
	{
		return false;
	}
	TArray<TArray<FNetPhysRenderedPose>> Poses;
	SampleOwnerPoses(Bodies, 5, Poses);
	const int32 DisplaceIndex = Poses[0].Num() - 1;
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	/** Moved ahead on the owner, the first body is corrected backwards and its offset points along its motion; the second the other way round. */
	Fixture.DisplaceOnClient(Bodies[0], OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.DisplaceOnClient(Bodies[1], OwnerClient, FVector(-DisplacementCm, 0.0, 0.0));
	SampleOwnerPoses(Bodies, 45, Poses);
	const FOffsetSummary Along = SummarizePoses(Poses[0], DisplaceIndex);
	const FOffsetSummary Against = SummarizePoses(Poses[1], DisplaceIndex);
	const int32 ProbeTick = 3;
	const bool bHasOffsets = Along.FirstSmoothingIndex != INDEX_NONE && Against.FirstSmoothingIndex != INDEX_NONE && Poses[0].IsValidIndex(Along.FirstSmoothingIndex + ProbeTick) && Poses[1].IsValidIndex(Against.FirstSmoothingIndex + ProbeTick);
	if (!Check(TEXT("ERR-02g.Offsets"), bHasOffsets && FMath::Abs(Along.FirstOffset.X - DisplacementCm) <= 1.0 && FMath::Abs(Against.FirstOffset.X + DisplacementCm) <= 1.0,
		FString::Printf(TEXT("with a multiplier of %.1f the two corrections left offsets that start at %.3f cm and %.3f cm along X (%.0f and -%.0f expected within 1 cm)"), Multiplier, Along.FirstOffset.X, Against.FirstOffset.X, DisplacementCm, DisplacementCm)))
	{
		return false;
	}
	OutOffsetAlongMotionCm = Poses[0][Along.FirstSmoothingIndex + ProbeTick].ErrorOffsetAtTickEnd.X;
	OutOffsetAgainstMotionCm = Poses[1][Against.FirstSmoothingIndex + ProbeTick].ErrorOffsetAtTickEnd.X;
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, DisplaceFrame);
	return true;
}

FNetPhysFlowErrorSpec::FOffsetSummary FNetPhysFlowErrorSpec::RunCorrectionOfFastBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, float DesyncTimeSeconds)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.RenderInterp.MaximumErrorCorrectionDesyncTimeBeforeSnapping"), FString::SanitizeFloat(DesyncTimeSeconds) });
	const FNetPhysBodyParams Params[] = { MakeDriftingBodyParams(0.0, 1000.0) };
	TArray<FNetPhysBodyId> Bodies;
	if (!SetUpBodies(Options, Params, Bodies))
	{
		return FOffsetSummary();
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	TArray<TArray<FNetPhysRenderedPose>> Poses;
	SampleOwnerPoses(Bodies, 5, Poses);
	const int32 DisplaceIndex = Poses[0].Num() - 1;
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Bodies[0], OwnerClient, FVector(0.0, 400.0, 0.0));
	SampleOwnerPoses(Bodies, 45, Poses);
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	Check(TEXT("ERR-03b.Resim"), NumResims == 1, FString::Printf(TEXT("with a desync time of %.1f s the 400 cm displacement was corrected by %d resimulations (one expected)"), DesyncTimeSeconds, NumResims));
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, DisplaceFrame);
	return SummarizePoses(Poses[0], DisplaceIndex);
}

int32 FNetPhysFlowErrorSpec::FindResimSample(const TArray<FPoseSample>& Samples, bool bOwner, int32 FromIndex) const
{
	return UE::NetPhysics::Tests::ErrorPoses::FindResimSample(Samples, bOwner, FromIndex);
}

void FNetPhysFlowErrorSpec::RunHeadMovedByResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, float DurationSeconds, float ExpectedDurationSeconds)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.RenderInterp.ErrorCorrectionDuration"), FString::SanitizeFloat(DurationSeconds) });
	FNetPhysBodyId Body;
	if (!SetUpOneBody(Options, MakeRestingBodyParams(), Body))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

	TArray<FPoseSample> Samples;
	SamplePoses(Body, 5, Samples);
	const FVector RestPosition = Samples.Last().Owner.Position;
	const int32 DisplaceIndex = Samples.Num() - 1;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);

	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	SamplePoses(Body, 45, Samples);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const int32 ResimIndex = FindResimSample(Samples, /*bOwner*/ true, DisplaceIndex);
	if (!Check(*FString::Printf(TEXT("%s.Resim"), IdPrefix), NumResims == 1 && ResimIndex != INDEX_NONE, FString::Printf(TEXT("the owner corrected the %.0f cm displacement with %d resimulations (one expected)"), DisplacementCm, NumResims)))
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
	Check(*FString::Printf(TEXT("%s.Head"), IdPrefix), FMath::Abs(PhysicsStepCm - DisplacementCm) <= OffsetToleranceCm, FString::Printf(TEXT("the resimulation moved the body's physics state by %.3f cm in one step (the %.0f cm displacement expected)"), PhysicsStepCm, DisplacementCm));

	/** Judged from the frame before the resimulation's step, so the move the displacement itself shows is left out. */
	const FOffsetSummary Offset = SummarizeOffset(Samples, /*bOwner*/ true, ResimIndex);
	LogValue(TEXT("MaxRenderedStepCm"), Offset.MaxRenderedStepCm);
	LogValue(TEXT("FirstOffsetCm"), Offset.FirstOffset.X);
	LogValue(TEXT("FirstSmoothingFramesAfterResim"), Offset.FirstSmoothingIndex == INDEX_NONE ? -1 : Offset.FirstSmoothingIndex - ResimIndex);
	Check(*FString::Printf(TEXT("%s.1"), IdPrefix), Offset.MaxRenderedStepCm <= MaxRenderedStepCm, FString::Printf(TEXT("the shown position moved at most %.3f cm between two frames from the resimulation on, while the physics state moved %.3f cm in one step; ceiling %.1f cm"), Offset.MaxRenderedStepCm, PhysicsStepCm, MaxRenderedStepCm));

	Check(*FString::Printf(TEXT("%s.2"), IdPrefix), Offset.FirstSmoothingIndex != INDEX_NONE && FMath::Abs(Offset.FirstOffset.X - DisplacementCm) <= OffsetToleranceCm && FMath::Abs(Offset.FirstOffset.Y) <= OffsetToleranceCm && FMath::Abs(Offset.FirstOffset.Z) <= OffsetToleranceCm,
		FString::Printf(TEXT("the error offset starts at (%.3f, %.3f, %.3f) cm, expected the %.0f cm the head moved along X"), Offset.FirstOffset.X, Offset.FirstOffset.Y, Offset.FirstOffset.Z, DisplacementCm));

	/** One engine frame is one physics tick here, so the frames the offset is shown on are the ticks it decays over. */
	const int32 NumSmoothingFrames = Offset.FirstSmoothingIndex == INDEX_NONE ? 0 : Offset.LastSmoothingIndex - Offset.FirstSmoothingIndex + 1;
	const int32 ExpectedTicks = FMath::RoundToInt32(ExpectedDurationSeconds / Fixture.GetStepSeconds());
	const double EndDistanceCm = FVector::Dist(Samples.Last().Owner.Position, RestPosition);
	LogValue(TEXT("SmoothingFrames"), NumSmoothingFrames);
	LogValue(TEXT("EndDistanceCm"), EndDistanceCm);
	Check(*FString::Printf(TEXT("%s.3"), IdPrefix), NumSmoothingFrames == ExpectedTicks && EndDistanceCm <= 0.1 && Samples.Last().Owner.ErrorOffsetAtTickEnd.IsZero(),
		FString::Printf(TEXT("the offset was shown on %d frames (%d expected for %.1f s) and the body is then shown %.4f cm from where it rests"), NumSmoothingFrames, ExpectedTicks, ExpectedDurationSeconds, EndDistanceCm));

	/** Linear decay: every tick takes the same share of the offset the decay started from. */
	double MaxDeviationFromLineCm = 0.0;
	for (int32 TickIndex = 0; TickIndex < NumSmoothingFrames; ++TickIndex)
	{
		const double ExpectedOffsetCm = DisplacementCm * static_cast<double>(NumSmoothingFrames - 1 - TickIndex) / static_cast<double>(NumSmoothingFrames);
		MaxDeviationFromLineCm = FMath::Max(MaxDeviationFromLineCm, FMath::Abs(Samples[Offset.FirstSmoothingIndex + TickIndex].Owner.ErrorOffsetAtTickEnd.X - ExpectedOffsetCm));
	}
	LogValue(TEXT("MaxDeviationFromLineCm"), MaxDeviationFromLineCm);
	Check(*FString::Printf(TEXT("%s.4"), IdPrefix), NumSmoothingFrames > 0 && MaxDeviationFromLineCm <= OffsetToleranceCm,
		FString::Printf(TEXT("over its %d frames the offset is at most %.3f cm from a straight line from %.0f cm to zero; tolerance %.1f cm"), NumSmoothingFrames, MaxDeviationFromLineCm, DisplacementCm, OffsetToleranceCm));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
	RecorderHash.Add(NumSmoothingFrames);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
