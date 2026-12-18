// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestScenario.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Containers/Map.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "Math/IntPoint.h"
#include "Math/UnrealMathUtility.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestRecorder.h"

namespace UE::NetPhysics::Tests
{

namespace Private
{
	static constexpr int32 NumScenarioMeasures = static_cast<int32>(ENetPhysScenarioMeasure::Num);
	/** Below this speed a body has no direction a correction could go against, in cm/s. */
	static constexpr double MinHeadingSpeed = 1.0;

	/** How many of the server frames [FromServerFrame, ToServerFrame] a world has a row of: the ones that start one of its local frames, every one for a world that steps at the server's rate. */
	static int32 CountLocalFrameStarts(const FNetPhysFixture& Fixture, int32 WorldIndex, int32 FromServerFrame, int32 ToServerFrame)
	{
		if (Fixture.GetWorldFrameRatio(WorldIndex) <= 1)
		{
			return ToServerFrame - FromServerFrame + 1;
		}
		int32 NumStarts = 0;
		for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
		{
			NumStarts += Fixture.LocalToServerFrame(WorldIndex, Fixture.ServerToLocalFrame(WorldIndex, ServerFrame)) == ServerFrame ? 1 : 0;
		}
		return NumStarts;
	}

	/** The last server frame at or before ServerFrame a world has a row of: ServerFrame itself for a world that steps at the server's rate. */
	static int32 GetLastLocalFrameStart(const FNetPhysFixture& Fixture, int32 WorldIndex, int32 ServerFrame)
	{
		return Fixture.GetWorldFrameRatio(WorldIndex) <= 1 ? ServerFrame : Fixture.LocalToServerFrame(WorldIndex, Fixture.ServerToLocalFrame(WorldIndex, ServerFrame));
	}

	/** How many fixture frames lie between two ticks of a world that steps slower than the server; 1 for every other world. */
	static int32 GetSampleStride(const FNetPhysFixture& Fixture, int32 WorldIndex)
	{
		const float ServerFrameSeconds = Fixture.GetFrameSeconds(FNetPhysFixture::ServerWorldIndex);
		if (Fixture.GetWorldFrameRatio(WorldIndex) <= 1 || ServerFrameSeconds <= 0.0f)
		{
			return 1;
		}
		return FMath::Max(1, FMath::RoundToInt32(Fixture.GetFrameSeconds(WorldIndex) / ServerFrameSeconds));
	}
}

FNetPhysScenario::FNetPhysScenario(FNetPhysFixture& InFixture, INetPhysChecks& InChecks, const FString& InCasePath)
	: Fixture(InFixture)
	, Checks(InChecks)
	, CasePath(InCasePath)
{
}

const TCHAR* FNetPhysScenario::GetMeasureName(ENetPhysScenarioMeasure Measure)
{
	switch (Measure)
	{
	case ENetPhysScenarioMeasure::HeadCorrection: return TEXT("HeadCorrection");
	case ENetPhysScenarioMeasure::PullBack: return TEXT("PullBack");
	case ENetPhysScenarioMeasure::DrawnSpeedSpread: return TEXT("DrawnSpeedSpread");
	case ENetPhysScenarioMeasure::FirstBeliefError: return TEXT("FirstBeliefError");
	case ENetPhysScenarioMeasure::RestDistance: return TEXT("RestDistance");
	default: return TEXT("None");
	}
}

void FNetPhysScenario::Track(FNetPhysBodyId Body, const TCHAR* Label)
{
	Tracked.Add({ Body, Label });
}

uint32 FNetPhysScenario::GetSentBytes(int32 WorldIndex) const
{
	const UWorld* World = Fixture.GetWorld(WorldIndex);
	const UNetDriver* NetDriver = World ? World->GetNetDriver() : nullptr;
	return NetDriver ? NetDriver->OutTotalBytes : 0;
}

void FNetPhysScenario::BeginPhase(const TCHAR* Name)
{
	if (OpenPhase != INDEX_NONE)
	{
		EndPhase();
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FPhase& Phase = Phases.AddDefaulted_GetRef();
	Phase.Name = Name;
	Phase.FirstSample = Samples.Num();
	Phase.FirstServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		Phase.FirstResims.Add(Recorder.NumResims(WorldIndex));
		Phase.FirstHeads.Add(Recorder.NumResimHeads(WorldIndex));
	}
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Phase.FirstSentBytes.Add(GetSentBytes(WorldIndex));
	}
	OpenPhase = Phases.Num() - 1;
}

void FNetPhysScenario::EndPhase()
{
	if (!Phases.IsValidIndex(OpenPhase))
	{
		return;
	}
	FPhase& Phase = Phases[OpenPhase];
	Phase.EndServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	MeasurePhase(Phase);
	Phase.bClosed = true;
	LogPhase(Phase);
	OpenPhase = INDEX_NONE;
}

void FNetPhysScenario::Tick(int32 NumEngineFrames)
{
	for (int32 FrameIndex = 0; FrameIndex < NumEngineFrames; ++FrameIndex)
	{
		Fixture.TickFrames(1);

		FFrameSample& Sample = Samples.AddDefaulted_GetRef();
		Sample.PhaseIndex = OpenPhase;
		const int32 ServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
			Sample.Leads.Add(Fixture.GetUpcomingServerFrame(WorldIndex) - ServerFrame);
			for (int32 TrackedIndex = 0; TrackedIndex < Tracked.Num(); ++TrackedIndex)
			{
				FNetPhysRenderedPose Pose;
				const bool bDrawn = Fixture.HasHost() && Fixture.GetHost().GetRenderedPose(Tracked[TrackedIndex].Body, WorldIndex, Pose);
				Sample.DrawnPositions.Add(Pose.Position);
				Sample.DrawnValid.Add(bDrawn);
			}
		}
		if (Phases.IsValidIndex(OpenPhase))
		{
			++Phases[OpenPhase].NumSamples;
		}
	}
}

int32 FNetPhysScenario::GetMeasureIndex(int32 ClientIndex, int32 TrackedIndex, ENetPhysScenarioMeasure Measure) const
{
	return (ClientIndex * Tracked.Num() + TrackedIndex) * Private::NumScenarioMeasures + static_cast<int32>(Measure);
}

int32 FNetPhysScenario::FindClosedPhase(const TCHAR* Name) const
{
	return Phases.IndexOfByPredicate([Name](const FPhase& Phase) { return Phase.bClosed && Phase.Name == Name; });
}

int32 FNetPhysScenario::FindTracked(const TCHAR* Label) const
{
	return Tracked.IndexOfByPredicate([Label](const FTrackedBody& Body) { return Body.Label == Label; });
}

void FNetPhysScenario::MeasureHeads(int32 WorldIndex, int32 BodyIndex, int32 FirstHead, double& OutHeadCorrectionCm, double& OutPullBackCm) const
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	OutHeadCorrectionCm = 0.0;
	OutPullBackCm = 0.0;
	const int32 NumHeads = Recorder.NumResimHeads(WorldIndex);
	for (int32 HeadIndex = FirstHead; HeadIndex < NumHeads; ++HeadIndex)
	{
		const FNetPhysResimHeadRow Head = Recorder.GetResimHead(WorldIndex, HeadIndex);
		if (Head.BodyIndex != BodyIndex)
		{
			continue;
		}
		const FVector Correction = Head.PositionAfter - Head.PositionBefore;
		OutHeadCorrectionCm = FMath::Max(OutHeadCorrectionCm, Correction.Size());
		if (Head.LinearVelocityBefore.Size() > Private::MinHeadingSpeed)
		{
			/** Plus zero: a negated zero would log as -0.000000. */
			OutPullBackCm = FMath::Max(OutPullBackCm, -FVector::DotProduct(Correction, Head.LinearVelocityBefore.GetSafeNormal())) + 0.0;
		}
	}
}

double FNetPhysScenario::MeasureDrawnSpeedSpread(const FPhase& Phase, int32 ClientIndex, int32 TrackedIndex) const
{
	const float FrameSeconds = Fixture.GetFrameSeconds(FNetPhysFixture::GetClientWorldIndex(ClientIndex));
	const int32 PoseIndex = ClientIndex * Tracked.Num() + TrackedIndex;
	/** A client that steps slower than the server draws the same pose until it ticks again: its speeds are read from one of its ticks to the next. */
	const int32 Stride = Private::GetSampleStride(Fixture, FNetPhysFixture::GetClientWorldIndex(ClientIndex));
	TArray<double> Speeds;
	for (int32 SampleIndex = Phase.FirstSample + Stride; SampleIndex < Phase.FirstSample + Phase.NumSamples; SampleIndex += Stride)
	{
		const FFrameSample& Previous = Samples[SampleIndex - Stride];
		const FFrameSample& Current = Samples[SampleIndex];
		if (Previous.DrawnValid.IsValidIndex(PoseIndex) && Current.DrawnValid.IsValidIndex(PoseIndex) && Previous.DrawnValid[PoseIndex] && Current.DrawnValid[PoseIndex] && FrameSeconds > 0.0f)
		{
			Speeds.Add(FVector::Dist(Previous.DrawnPositions[PoseIndex], Current.DrawnPositions[PoseIndex]) / FrameSeconds);
		}
	}
	const int32 NumSpeeds = Speeds.Num();
	if (NumSpeeds == 0)
	{
		return -1.0;
	}
	double MeanSpeed = 0.0;
	for (int32 SpeedIndex = 0; SpeedIndex < NumSpeeds; ++SpeedIndex)
	{
		MeanSpeed += Speeds[SpeedIndex] / NumSpeeds;
	}
	double Variance = 0.0;
	for (int32 SpeedIndex = 0; SpeedIndex < NumSpeeds; ++SpeedIndex)
	{
		Variance += FMath::Square(Speeds[SpeedIndex] - MeanSpeed) / NumSpeeds;
	}
	return FMath::Sqrt(Variance);
}

void FNetPhysScenario::MeasureReport(const FPhase& Phase, int32 ClientIndex, FNetPhysScenarioReport& OutReport) const
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	const double Seconds = static_cast<double>(Phase.NumSamples) * Fixture.GetFrameSeconds(FNetPhysFixture::ServerWorldIndex);

	OutReport = FNetPhysScenarioReport();
	OutReport.NumEngineFrames = Phase.NumSamples;
	const int32 FirstResim = Phase.FirstResims.IsValidIndex(ClientIndex) ? Phase.FirstResims[ClientIndex] : 0;
	const int32 NumResimsNow = Recorder.NumResims(WorldIndex);
	OutReport.NumResims = NumResimsNow - FirstResim;
	int32 NumResimSteps = 0;
	for (int32 ResimIndex = FirstResim; ResimIndex < NumResimsNow; ++ResimIndex)
	{
		const int32 NumSteps = Recorder.GetResim(WorldIndex, ResimIndex).NumSteps;
		NumResimSteps += NumSteps;
		OutReport.MaxResimDepth = FMath::Max(OutReport.MaxResimDepth, NumSteps);
	}
	OutReport.MeanResimDepth = OutReport.NumResims > 0 ? static_cast<double>(NumResimSteps) / OutReport.NumResims : 0.0;

	bool bHasLead = false;
	for (int32 SampleIndex = Phase.FirstSample; SampleIndex < Phase.FirstSample + Phase.NumSamples; ++SampleIndex)
	{
		const FFrameSample& Sample = Samples[SampleIndex];
		if (Sample.Leads.IsValidIndex(ClientIndex))
		{
			OutReport.MinLead = bHasLead ? FMath::Min(OutReport.MinLead, Sample.Leads[ClientIndex]) : Sample.Leads[ClientIndex];
			OutReport.MaxLead = bHasLead ? FMath::Max(OutReport.MaxLead, Sample.Leads[ClientIndex]) : Sample.Leads[ClientIndex];
			bHasLead = true;
		}
	}

	if (Seconds > 0.0)
	{
		OutReport.ResimsPerSecond = OutReport.NumResims / Seconds;
		const uint32 ClientSentBytes = Phase.FirstSentBytes.IsValidIndex(WorldIndex) ? GetSentBytes(WorldIndex) - Phase.FirstSentBytes[WorldIndex] : 0;
		const uint32 ServerSentBytes = Phase.FirstSentBytes.IsValidIndex(FNetPhysFixture::ServerWorldIndex) ? GetSentBytes(FNetPhysFixture::ServerWorldIndex) - Phase.FirstSentBytes[FNetPhysFixture::ServerWorldIndex] : 0;
		OutReport.SentBitsPerSecond = 8.0 * ClientSentBytes / Seconds;
		OutReport.ServerSentBitsPerSecond = 8.0 * ServerSentBytes / Seconds;
	}
}

void FNetPhysScenario::MeasurePhase(FPhase& Phase) const
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumClients = Fixture.NumClients();
	const int32 LastServerFrame = Phase.EndServerFrame - 1;
	Phase.Measures.Init(-1.0, NumClients * Tracked.Num() * Private::NumScenarioMeasures);
	Phase.Reports.SetNum(NumClients);
	for (int32 ClientIndex = 0; ClientIndex < NumClients; ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		for (int32 TrackedIndex = 0; TrackedIndex < Tracked.Num(); ++TrackedIndex)
		{
			const int32 BodyIndex = Tracked[TrackedIndex].Body.Index;
			double HeadCorrectionCm = 0.0;
			double PullBackCm = 0.0;
			MeasureHeads(WorldIndex, BodyIndex, Phase.FirstHeads.IsValidIndex(ClientIndex) ? Phase.FirstHeads[ClientIndex] : 0, HeadCorrectionCm, PullBackCm);
			Phase.Measures[GetMeasureIndex(ClientIndex, TrackedIndex, ENetPhysScenarioMeasure::HeadCorrection)] = HeadCorrectionCm;
			Phase.Measures[GetMeasureIndex(ClientIndex, TrackedIndex, ENetPhysScenarioMeasure::PullBack)] = PullBackCm;
			Phase.Measures[GetMeasureIndex(ClientIndex, TrackedIndex, ENetPhysScenarioMeasure::DrawnSpeedSpread)] = MeasureDrawnSpeedSpread(Phase, ClientIndex, TrackedIndex);

			int32 NumFramesCompared = 0;
			const double FirstBeliefErrorCm = Recorder.MeasureMaxPositionError(WorldIndex, FNetPhysFixture::ServerWorldIndex, BodyIndex, Phase.FirstServerFrame, LastServerFrame, ENetPhysPass::First, NumFramesCompared);
			Phase.Measures[GetMeasureIndex(ClientIndex, TrackedIndex, ENetPhysScenarioMeasure::FirstBeliefError)] = NumFramesCompared > 0 ? FirstBeliefErrorCm : -1.0;

			FNetPhysStateRow ClientRow;
			FNetPhysStateRow ServerRow;
			const int32 RestServerFrame = Private::GetLastLocalFrameStart(Fixture, WorldIndex, LastServerFrame);
			const bool bHasRest = Recorder.FindState(WorldIndex, BodyIndex, RestServerFrame, ENetPhysPass::Last, ClientRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, BodyIndex, RestServerFrame, ENetPhysPass::Last, ServerRow);
			Phase.Measures[GetMeasureIndex(ClientIndex, TrackedIndex, ENetPhysScenarioMeasure::RestDistance)] = bHasRest ? FVector::Dist(ClientRow.Position, ServerRow.Position) : -1.0;
		}
		MeasureReport(Phase, ClientIndex, Phase.Reports[ClientIndex]);
	}
}

void FNetPhysScenario::LogPhase(const FPhase& Phase) const
{
	for (int32 ClientIndex = 0; ClientIndex < Phase.Reports.Num(); ++ClientIndex)
	{
		for (int32 TrackedIndex = 0; TrackedIndex < Tracked.Num(); ++TrackedIndex)
		{
			for (int32 MeasureIndex = 0; MeasureIndex < Private::NumScenarioMeasures; ++MeasureIndex)
			{
				const ENetPhysScenarioMeasure Measure = static_cast<ENetPhysScenarioMeasure>(MeasureIndex);
				UE_LOGF(LogNetPhysicsTests, Display, "ScenarioMeasure Path=%ls Phase=%ls Body=%ls Client=%d Measure=%ls Value=%.6f", *CasePath, *Phase.Name, *Tracked[TrackedIndex].Label, ClientIndex,
					GetMeasureName(Measure), Phase.Measures[GetMeasureIndex(ClientIndex, TrackedIndex, Measure)]);
			}
		}
		const FNetPhysScenarioReport& Report = Phase.Reports[ClientIndex];
		UE_LOGF(LogNetPhysicsTests, Display, "ScenarioReport Path=%ls Phase=%ls Client=%d Frames=%d Resims=%d ResimsPerSecond=%.3f MaxResimDepth=%d MeanResimDepth=%.3f MinLead=%d MaxLead=%d SentBitsPerSecond=%.0f ServerSentBitsPerSecond=%.0f",
			*CasePath, *Phase.Name, ClientIndex, Report.NumEngineFrames, Report.NumResims, Report.ResimsPerSecond, Report.MaxResimDepth, Report.MeanResimDepth, Report.MinLead, Report.MaxLead, Report.SentBitsPerSecond, Report.ServerSentBitsPerSecond);
	}
}

double FNetPhysScenario::GetMeasure(const TCHAR* Phase, const TCHAR* Body, int32 ClientIndex, ENetPhysScenarioMeasure Measure) const
{
	const int32 PhaseIndex = FindClosedPhase(Phase);
	const int32 TrackedIndex = FindTracked(Body);
	if (PhaseIndex == INDEX_NONE || TrackedIndex == INDEX_NONE || ClientIndex < 0 || Measure == ENetPhysScenarioMeasure::Num)
	{
		return -1.0;
	}
	const TArray<double>& Measures = Phases[PhaseIndex].Measures;
	const int32 MeasureIndex = GetMeasureIndex(ClientIndex, TrackedIndex, Measure);
	return Measures.IsValidIndex(MeasureIndex) ? Measures[MeasureIndex] : -1.0;
}

bool FNetPhysScenario::GetReport(const TCHAR* Phase, int32 ClientIndex, FNetPhysScenarioReport& OutReport) const
{
	const int32 PhaseIndex = FindClosedPhase(Phase);
	if (PhaseIndex == INDEX_NONE || !Phases[PhaseIndex].Reports.IsValidIndex(ClientIndex))
	{
		return false;
	}
	OutReport = Phases[PhaseIndex].Reports[ClientIndex];
	return true;
}

bool FNetPhysScenario::Judge(const TCHAR* IdPrefix, TConstArrayView<FNetPhysScenarioCeiling> Ceilings)
{
	bool bAllHold = true;
	for (int32 RowIndex = 0; RowIndex < Ceilings.Num(); ++RowIndex)
	{
		const FNetPhysScenarioCeiling& Row = Ceilings[RowIndex];
		const TCHAR* MeasureName = GetMeasureName(Row.Measure);
		const FString Id = FString::Printf(TEXT("%s.%s.%s.C%d.%s"), IdPrefix, Row.Phase, Row.Body, Row.ClientIndex, MeasureName);
		const double Value = GetMeasure(Row.Phase, Row.Body, Row.ClientIndex, Row.Measure);
		const bool bMeasured = Value >= 0.0;
		const FString Message = bMeasured
			? FString::Printf(TEXT("in phase %s the %s of %s on client %d is %.4f, ceiling %.4f"), Row.Phase, MeasureName, Row.Body, Row.ClientIndex, Value, Row.Ceiling)
			: FString::Printf(TEXT("the scenario has no %s of %s on client %d in a closed phase %s"), MeasureName, Row.Body, Row.ClientIndex, Row.Phase);
		bAllHold &= Checks.Check(*Id, bMeasured && Value <= Row.Ceiling, Message);
	}
	return bAllHold;
}

TArray<FNetPhysScenarioTrajectoryRow> FNetPhysScenario::GetServerTrajectory() const
{
	TArray<FNetPhysScenarioTrajectoryRow> Rows;
	if (Phases.IsEmpty())
	{
		return Rows;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 FirstServerFrame = Phases[0].FirstServerFrame;
	for (int32 TrackedIndex = 0; TrackedIndex < Tracked.Num(); ++TrackedIndex)
	{
		const int32 BodyIndex = Tracked[TrackedIndex].Body.Index;
		const int32 LastServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, BodyIndex);
		for (int32 ServerFrame = FirstServerFrame; ServerFrame <= LastServerFrame; ++ServerFrame)
		{
			FNetPhysStateRow Row;
			if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, BodyIndex, ServerFrame, ENetPhysPass::Last, Row))
			{
				Rows.Add({ TrackedIndex, ServerFrame - FirstServerFrame, Row.Position });
			}
		}
	}
	return Rows;
}

double FNetPhysScenario::CompareTrajectories(TConstArrayView<FNetPhysScenarioTrajectoryRow> First, TConstArrayView<FNetPhysScenarioTrajectoryRow> Second, int32& OutNumRowsCompared)
{
	TMap<FIntPoint, FVector> SecondPositions;
	SecondPositions.Reserve(Second.Num());
	for (int32 RowIndex = 0; RowIndex < Second.Num(); ++RowIndex)
	{
		SecondPositions.Add(FIntPoint(Second[RowIndex].TrackedIndex, Second[RowIndex].Frame), Second[RowIndex].Position);
	}
	OutNumRowsCompared = 0;
	double MaxDistanceCm = 0.0;
	for (int32 RowIndex = 0; RowIndex < First.Num(); ++RowIndex)
	{
		if (const FVector* SecondPosition = SecondPositions.Find(FIntPoint(First[RowIndex].TrackedIndex, First[RowIndex].Frame)))
		{
			++OutNumRowsCompared;
			MaxDistanceCm = FMath::Max(MaxDistanceCm, FVector::Dist(First[RowIndex].Position, *SecondPosition));
		}
	}
	return MaxDistanceCm;
}

bool FNetPhysScenario::CheckConverged(const TCHAR* Id, double ToleranceCm, int32 NumServerFrames)
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	double WorstCm = 0.0;
	int32 WorstTracked = INDEX_NONE;
	int32 WorstClient = INDEX_NONE;
	bool bAllCompared = Tracked.Num() > 0 && Fixture.NumClients() > 0;
	for (int32 TrackedIndex = 0; TrackedIndex < Tracked.Num(); ++TrackedIndex)
	{
		const int32 BodyIndex = Tracked[TrackedIndex].Body.Index;
		const int32 LastServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, BodyIndex);
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			int32 NumFramesCompared = 0;
			const double ErrorCm = Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(ClientIndex), FNetPhysFixture::ServerWorldIndex, BodyIndex, LastServerFrame - NumServerFrames + 1, LastServerFrame, ENetPhysPass::Last, NumFramesCompared);
			bAllCompared &= NumFramesCompared == Private::CountLocalFrameStarts(Fixture, FNetPhysFixture::GetClientWorldIndex(ClientIndex), LastServerFrame - NumServerFrames + 1, LastServerFrame);
			if (WorstTracked == INDEX_NONE || ErrorCm > WorstCm)
			{
				WorstCm = ErrorCm;
				WorstTracked = TrackedIndex;
				WorstClient = ClientIndex;
			}
		}
	}
	const FString WorstLabel = Tracked.IsValidIndex(WorstTracked) ? Tracked[WorstTracked].Label : FString(TEXT("none"));
	return Checks.Check(Id, bAllCompared && WorstCm <= ToleranceCm, FString::Printf(TEXT("on the last %d server frames every tracked body is within %.2f cm of the server's on every client: the farthest is %s on client %d at %.4f cm (every frame compared: %d)"),
		NumServerFrames, ToleranceCm, *WorstLabel, WorstClient, WorstCm, bAllCompared ? 1 : 0));
}

bool FNetPhysScenario::CheckConvergedByBody(const TCHAR* Id, double ToleranceCm, TConstArrayView<const TCHAR*> OtherLabels, double OtherToleranceCm, int32 NumServerFrames)
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	bool bAllCompared = Tracked.Num() > 0 && Fixture.NumClients() > 0;
	bool bAllWithin = true;
	FString Measured;
	for (int32 TrackedIndex = 0; TrackedIndex < Tracked.Num(); ++TrackedIndex)
	{
		const int32 BodyIndex = Tracked[TrackedIndex].Body.Index;
		const FString& Label = Tracked[TrackedIndex].Label;
		const bool bOther = OtherLabels.ContainsByPredicate([&Label](const TCHAR* OtherLabel) { return Label == OtherLabel; });
		const double BodyToleranceCm = bOther ? OtherToleranceCm : ToleranceCm;
		const int32 LastServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, BodyIndex);
		double WorstCm = 0.0;
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			int32 NumFramesCompared = 0;
			const double ErrorCm = Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(ClientIndex), FNetPhysFixture::ServerWorldIndex, BodyIndex, LastServerFrame - NumServerFrames + 1, LastServerFrame, ENetPhysPass::Last, NumFramesCompared);
			bAllCompared &= NumFramesCompared == Private::CountLocalFrameStarts(Fixture, FNetPhysFixture::GetClientWorldIndex(ClientIndex), LastServerFrame - NumServerFrames + 1, LastServerFrame);
			WorstCm = FMath::Max(WorstCm, ErrorCm);
		}
		bAllWithin &= WorstCm <= BodyToleranceCm;
		FNetPhysStateRow ServerRow;
		Recorder.FindState(FNetPhysFixture::ServerWorldIndex, BodyIndex, LastServerFrame, ENetPhysPass::Last, ServerRow);
		Measured += FString::Printf(TEXT("%s%s %.4f cm (at most %.2f cm; the server's moves at %.2f cm/s)"), TrackedIndex > 0 ? TEXT(", ") : TEXT(""), *Label, WorstCm, BodyToleranceCm, ServerRow.LinearVelocity.Size());
	}
	return Checks.Check(Id, bAllCompared && bAllWithin, FString::Printf(TEXT("on the last %d server frames every tracked body is within its tolerance of the server's on every client; the farthest client has: %s (every frame compared: %d)"),
		NumServerFrames, *Measured, bAllCompared ? 1 : 0));
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
