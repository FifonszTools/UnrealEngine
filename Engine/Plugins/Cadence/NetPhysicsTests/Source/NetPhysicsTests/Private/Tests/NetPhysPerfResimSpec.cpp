// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysPerfStats.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Perf, resimulation: what a client's resimulation costs by body count and depth, and what the bubble and adaptive coalescing save. Measured and reported, with no ceiling on any number. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysPerfResimSpec, "Perf", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
	struct FGridVariant
	{
		int32 NumBodies = 10;
		int32 LagFrames = 3;
		bool bBubble = false;
		/** The supported latency of the physics prediction settings in ms; 0 leaves the engine's default. */
		float LatencyMs = 0.0f;
	};

	/** What one displacement of the first body of the grid cost the owner. */
	struct FGridRepeat
	{
		int32 NumResims = 0;
		int32 NumFrames = 0;
		int32 NumSteps = 0;
		/** Rows of the first resimulation: one per body and solver step, by the body's resimulation type as the step begins. */
		int32 NumBodySteps = 0;
		int32 NumFullBodySteps = 0;
		int32 NumFrozenBodySteps = 0;
		double ErrorCm = 0.0;
		double LoopMs = 0.0;
		double ResimFrameMs = 0.0;
		double PlainFrameMs = 0.0;
	};

	struct FGridRun
	{
		TArray<FGridRepeat> Repeats;
		int32 RewindFrames = 0;
		/** What the server sent the owner over the displacements, in bits per second, and the data rate its connection is limited to in bytes per second. */
		double ServerToOwnerBitsPerSecond = 0.0;
		int32 ConnectionRate = 0;
		double MeanFullBodySteps = 0.0;
		double MedianLoopMs = 0.0;
	};

	enum class ECoalescingScene : uint8
	{
		/** A body without gravity under a scripted acceleration in every world. */
		FreeBody,
		/** A pawn whose owner changes its input on every frame. */
		Pawn,
		/** The free body with a grid of bodies at rest on the floor under it: steps that cost something. */
		FreeBodyAmongBodies,
	};

	/** What one run of a coalescing scene measured on the owner, with frames relative to the frame the body was displaced on. */
	struct FCoalescingRun
	{
		int32 NumResims = 0;
		int32 FirstResimStartOffset = 0;
		int32 FirstResimFrames = 0;
		int32 FirstResimSteps = 0;
		int32 TotalResimFrames = 0;
		int32 TotalResimSteps = 0;
		double FirstLoopMs = 0.0;
		double TotalLoopMs = 0.0;
		double ErrorToServerCm = 0.0;
		double RestingBodiesErrorCm = 0.0;
		/** The body's forward position per server frame from the displaced frame on. */
		TArray<FVector> OwnerPositions;
		TArray<bool> OwnerHasPosition;
	};

	/** Logs a number that repeats from run to run and feeds it into the hash. */
	void LogCount(const TCHAR* Measure, const FString& Variant, double Value);
	/** Logs the median and the minimum of a real time; machine time is not hashed. */
	void LogWall(const TCHAR* Measure, const FString& Variant, const UE::NetPhysics::Tests::PerfStats::FWallSamples& Samples);

	/** A grid of bodies at rest on the floor; the first one is moved 50 cm on the owner NumGridRepeats times, each time until its correction is over. False when the fixture could not run it. */
	bool RunGrid(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, const FGridVariant& Variant, const FString& Label, FGridRun& OutRun);
	void RunResimCost(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, int32 NumBodies);
	void RunBubbleGain(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, int32 NumBodies);

	/** One run of a coalescing scene: displaced 50 cm on the owner once, then the frames kept. False when the fixture could not run it. */
	bool RunCoalescingScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ECoalescingScene Scene, bool bCoalescing, bool bWriteHistory, FCoalescingRun& OutRun);
	/** The largest distance between the owner's forward positions of two runs over the frames after the first resimulation of the first. */
	static double MeasureEndDifference(const FCoalescingRun& Run, const FCoalescingRun& Reference, int32& OutNumFramesWithBoth);
	void RunCoalescingGain(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, ECoalescingScene Scene, const TCHAR* SceneLabel);

	/** The move input the owner feeds on the frame of an index: a falling sawtooth, so the largest input of a group of frames is its first. */
	static float GetSawtoothMove(int32 FrameIndex)
	{
		return 1.0f - 0.07f * static_cast<float>(FrameIndex % 8);
	}

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 NumGridRepeats = 5;
	static constexpr int32 NumCoalescingRepeats = 3;
	static constexpr int32 NumCoalescingSettings = 3;
	static constexpr int32 NumFramesKept = 60;
	static constexpr int32 NumFramesCompared = 40;
	static constexpr int32 NumRestingBodies = 50;
	static constexpr double GridSpacingCm = 250.0;
	static constexpr int32 ResimTypeFull = 0;
	static constexpr int32 ResimTypeFrozen = 2;
	/** The engine resimulates from 10 cm of error against a position rounded to whole centimetres: a body farther from the server than both was not corrected. */
	static constexpr double CorrectedCm = 11.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysPerfResimSpec)

void FNetPhysPerfResimSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		const ENetPhysHostCapability PawnNeeds = ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn;

		Case(TEXT("PRF-01a Resimulation cost, 10 bodies at lag 3, 8 and 15"), [this, Context]()
		{
			RunResimCost(Context, TEXT("PRF-01a"), 10);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("PRF-01b Resimulation cost, 50 bodies at lag 3, 8 and 15"), [this, Context]()
		{
			RunResimCost(Context, TEXT("PRF-01b"), 50);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("PRF-01c Resimulation cost, 200 bodies at lag 3, 8 and 15"), [this, Context]()
		{
			RunResimCost(Context, TEXT("PRF-01c"), 200);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("PRF-02a Bubble resimulation gain, 50 bodies"), [this, Context]()
		{
			RunBubbleGain(Context, TEXT("PRF-02a"), 50);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("PRF-02b Bubble resimulation gain, 200 bodies"), [this, Context]()
		{
			RunBubbleGain(Context, TEXT("PRF-02b"), 200);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("PRF-03a Adaptive coalescing gain and error, free body"), [this, Context]()
		{
			RunCoalescingGain(Context, TEXT("PRF-03a"), ECoalescingScene::FreeBody, TEXT("Body"));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("PRF-03b Adaptive coalescing gain and error, pawn with input"), [this, Context]()
		{
			RunCoalescingGain(Context, TEXT("PRF-03b"), ECoalescingScene::Pawn, TEXT("Pawn"));
		}, PawnNeeds);

		Case(TEXT("PRF-03c Adaptive coalescing gain and error, free body among 50 bodies at rest"), [this, Context]()
		{
			RunCoalescingGain(Context, TEXT("PRF-03c"), ECoalescingScene::FreeBodyAmongBodies, TEXT("BodyAmong050"));
		}, ENetPhysHostCapability::Body);
	});
}

void FNetPhysPerfResimSpec::LogCount(const TCHAR* Measure, const FString& Variant, double Value)
{
	LogValue(*UE::NetPhysics::Tests::PerfStats::MakeCountKey(Measure, Variant), Value);
	RecorderHash.Add(Value);
}

void FNetPhysPerfResimSpec::LogWall(const TCHAR* Measure, const FString& Variant, const UE::NetPhysics::Tests::PerfStats::FWallSamples& Samples)
{
	using namespace UE::NetPhysics::Tests;

	LogValue(*PerfStats::MakeWallKey(Measure, TEXT("Median"), Variant), Samples.GetMedian());
	LogValue(*PerfStats::MakeWallKey(Measure, TEXT("Min"), Variant), Samples.GetMin());
}

bool FNetPhysPerfResimSpec::RunGrid(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, const FGridVariant& Variant, const FString& Label, FGridRun& OutRun)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.LagFrames = static_cast<uint32>(Variant.LagFrames);
	if (Variant.LatencyMs > 0.0f)
	{
		Options.PhysicsSettings.PhysicsPrediction.MaxSupportedLatencyPrediction = Variant.LatencyMs;
	}
	Options.CVars.Add({ TEXT("p.Chaos.BubbleResim.Enable"), Variant.bBubble ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	/** A square grid with gaps wider than a body: every body rests on the floor alone, and the first one has room to be moved away from the others. */
	const int32 NumColumns = FMath::CeilToInt32(FMath::Sqrt(static_cast<float>(Variant.NumBodies)));
	const double GridOffset = 0.5 * GridSpacingCm * static_cast<double>(NumColumns - 1);
	TArray<FNetPhysBodyId> Bodies;
	for (int32 BodyIndex = 0; BodyIndex < Variant.NumBodies; ++BodyIndex)
	{
		FNetPhysBodyParams BodyParams;
		BodyParams.Location = FVector(GridSpacingCm * static_cast<double>(BodyIndex % NumColumns) - GridOffset, GridSpacingCm * static_cast<double>(BodyIndex / NumColumns) - GridOffset, Host.GetBodyHalfHeight() + 1.0);
		Bodies.Add(Host.SpawnBody(BodyParams));
	}
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated(600))
	{
		return false;
	}
	Fixture.TickPhysicsFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	OutRun.RewindFrames = FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(OwnerWorld));

	/** Long enough for the server's state of the displaced frame to come back, for the resimulation, and for the frames after it. */
	const int32 NumFramesPerRepeat = 3 * (2 * Variant.LagFrames + 1) + 30;
	const int64 SentBefore = PerfStats::GetServerSentBytes(Fixture, OwnerClient);
	OutRun.ConnectionRate = PerfStats::GetConnectionRate(Fixture, OwnerClient);
	for (int32 RepeatIndex = 0; RepeatIndex < NumGridRepeats; ++RepeatIndex)
	{
		FGridRepeat Repeat;
		const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
		Fixture.DisplaceOnClient(Bodies[0], OwnerClient, FVector(-50.0, 0.0, 0.0));

		PerfStats::FWallSamples PlainFrames;
		int32 NumResimsSeen = NumResimsBefore;
		for (int32 FrameIndex = 0; FrameIndex < NumFramesPerRepeat; ++FrameIndex)
		{
			const double StartMs = PerfStats::GetNowMs();
			Fixture.TickFrames(1);
			const double FrameMs = PerfStats::GetNowMs() - StartMs;
			const int32 NumResimsNow = Recorder.NumResims(OwnerWorld);
			if (NumResimsNow == NumResimsSeen)
			{
				PlainFrames.Add(FrameMs);
			}
			else if (NumResimsSeen == NumResimsBefore)
			{
				Repeat.ResimFrameMs = FrameMs;
			}
			NumResimsSeen = NumResimsNow;
		}

		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
		const int32 Pass = NumResimsBefore + 1;
		Repeat.NumResims = NumResimsSeen - NumResimsBefore;
		Repeat.NumFrames = Resim.HeadLocalFrame != INDEX_NONE ? Resim.HeadLocalFrame - Resim.StartLocalFrame : 0;
		Repeat.NumSteps = Resim.NumSteps;
		Repeat.NumBodySteps = Repeat.NumResims > 0 ? Recorder.CountStatesInPass(OwnerWorld, Pass) : 0;
		Repeat.NumFullBodySteps = Repeat.NumResims > 0 ? Recorder.CountStatesInPass(OwnerWorld, Pass, ResimTypeFull) : 0;
		Repeat.NumFrozenBodySteps = Repeat.NumResims > 0 ? Recorder.CountStatesInPass(OwnerWorld, Pass, ResimTypeFrozen) : 0;
		Repeat.LoopMs = Resim.Seconds * 1000.0;
		Repeat.PlainFrameMs = PlainFrames.GetMedian();

		const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Bodies[0].Index);
		int32 NumFramesWithBoth = 0;
		const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Bodies[0].Index, LatestServerFrame - 4, LatestServerFrame, ENetPhysPass::Last, NumFramesWithBoth);
		Repeat.ErrorCm = NumFramesWithBoth > 0 ? ErrorCm : TNumericLimits<double>::Max();
		OutRun.Repeats.Add(Repeat);
	}

	OutRun.ServerToOwnerBitsPerSecond = 8.0 * static_cast<double>(PerfStats::GetServerSentBytes(Fixture, OwnerClient) - SentBefore) * PerfStats::GetFramesPerSecond(Fixture) / static_cast<double>(NumGridRepeats * NumFramesPerRepeat);

	/** Hard: every displacement was answered by a resimulation over more than one step with a row of every body on every step, and it put the body back. */
	bool bEveryRepeatResimulated = true;
	bool bEveryRepeatTimed = true;
	bool bBubbleAsSet = true;
	double SumResims = 0.0;
	double SumFrames = 0.0;
	double SumSteps = 0.0;
	double SumBodySteps = 0.0;
	double SumFullBodySteps = 0.0;
	double SumFrozenBodySteps = 0.0;
	double MaxErrorCm = 0.0;
	PerfStats::FWallSamples LoopMs;
	PerfStats::FWallSamples ResimFrameExtraMs;
	PerfStats::FWallSamples PlainFrameMs;
	for (int32 RepeatIndex = 0; RepeatIndex < OutRun.Repeats.Num(); ++RepeatIndex)
	{
		const FGridRepeat& Repeat = OutRun.Repeats[RepeatIndex];
		bEveryRepeatResimulated &= Repeat.NumResims >= 1 && Repeat.NumSteps >= 2 && Repeat.NumFrames >= Repeat.NumSteps && Repeat.NumBodySteps == Variant.NumBodies * Repeat.NumSteps && Repeat.ErrorCm <= CorrectedCm;
		bEveryRepeatTimed &= Repeat.LoopMs > 0.0 && Repeat.ResimFrameMs > 0.0 && Repeat.PlainFrameMs > 0.0;
		bBubbleAsSet &= Variant.bBubble ? (Repeat.NumFrozenBodySteps > 0 && Repeat.NumFullBodySteps >= Repeat.NumSteps && Repeat.NumFullBodySteps < Repeat.NumBodySteps) : (Repeat.NumFrozenBodySteps == 0 && Repeat.NumFullBodySteps == Repeat.NumBodySteps);
		SumResims += Repeat.NumResims;
		SumFrames += Repeat.NumFrames;
		SumSteps += Repeat.NumSteps;
		SumBodySteps += Repeat.NumBodySteps;
		SumFullBodySteps += Repeat.NumFullBodySteps;
		SumFrozenBodySteps += Repeat.NumFrozenBodySteps;
		MaxErrorCm = FMath::Max(MaxErrorCm, Repeat.ErrorCm);
		LoopMs.Add(Repeat.LoopMs);
		ResimFrameExtraMs.Add(Repeat.ResimFrameMs - Repeat.PlainFrameMs);
		PlainFrameMs.Add(Repeat.PlainFrameMs);
		RecorderHash.Add(Repeat.NumResims);
		RecorderHash.Add(Repeat.NumFrames);
		RecorderHash.Add(Repeat.NumSteps);
		RecorderHash.Add(Repeat.NumBodySteps);
		RecorderHash.Add(Repeat.NumFullBodySteps);
		RecorderHash.Add(Repeat.NumFrozenBodySteps);
	}
	const double NumRepeats = static_cast<double>(FMath::Max(OutRun.Repeats.Num(), 1));
	OutRun.MeanFullBodySteps = SumFullBodySteps / NumRepeats;
	OutRun.MedianLoopMs = LoopMs.GetMedian();

	/** Deterministic: means over the displacements of the variant; the first resimulation of each is the one counted and timed. */
	LogCount(TEXT("RewindFrames"), Label, OutRun.RewindFrames);
	LogCount(TEXT("ConnectionRateBytesPerSecond"), Label, OutRun.ConnectionRate);
	LogValue(*PerfStats::MakeNetKey(TEXT("BitsPerSecond"), FString::Printf(TEXT("ServerToOwner_%s"), *Label)), OutRun.ServerToOwnerBitsPerSecond);
	LogCount(TEXT("Resims"), Label, SumResims);
	LogCount(TEXT("ResimFrames"), Label, SumFrames / NumRepeats);
	LogCount(TEXT("ResimSteps"), Label, SumSteps / NumRepeats);
	LogCount(TEXT("ResimBodySteps"), Label, SumBodySteps / NumRepeats);
	LogCount(TEXT("ResimBodyStepsFull"), Label, OutRun.MeanFullBodySteps);
	LogCount(TEXT("ResimBodyStepsFrozen"), Label, SumFrozenBodySteps / NumRepeats);

	/** Real time: the resimulation's steps as the recorder's callback times them, and the frame that held the resimulation against the median frame without one. */
	LogWall(TEXT("ResimLoopMs"), Label, LoopMs);
	LogWall(TEXT("ResimFrameExtraMs"), Label, ResimFrameExtraMs);
	LogWall(TEXT("PlainFrameMs"), Label, PlainFrameMs);
	LogValue(*PerfStats::MakeWallKey(TEXT("ResimLoopMsPerStep"), TEXT("Median"), Label), SumSteps > 0.0 ? OutRun.MedianLoopMs * NumRepeats / SumSteps : 0.0);
	LogValue(*PerfStats::MakeWallKey(TEXT("ResimLoopUsPerFullBodyStep"), TEXT("Median"), Label), OutRun.MeanFullBodySteps > 0.0 ? 1000.0 * OutRun.MedianLoopMs / OutRun.MeanFullBodySteps : 0.0);
	LogCount(TEXT("ErrorCmAfterCorrection"), Label, MaxErrorCm);

	Check(*FString::Printf(TEXT("%s.Script"), CaseId), bEveryRepeatResimulated && bBubbleAsSet,
		FString::Printf(TEXT("%s: %d displacements of one body among %d on the owner gave %.0f resimulations, a first one of %.1f frames in %.1f steps on average with %.1f rows of the %d bodies (%.1f fully resimulated, %.1f frozen), and left the body %.3f cm from the server; expected at least one resimulation per displacement over two or more steps with a row per body and step, the body within %.0f cm, and %s"),
			*Label, OutRun.Repeats.Num(), Variant.NumBodies, SumResims, SumFrames / NumRepeats, SumSteps / NumRepeats, SumBodySteps / NumRepeats, Variant.NumBodies, OutRun.MeanFullBodySteps, SumFrozenBodySteps / NumRepeats, MaxErrorCm, CorrectedCm,
			Variant.bBubble ? TEXT("with the bubble on some bodies frozen and the displaced one resimulated") : TEXT("with the bubble off every body resimulated")));
	Check(*FString::Printf(TEXT("%s.Measured"), CaseId), bEveryRepeatTimed,
		FString::Printf(TEXT("%s: the first resimulation of every displacement has a real time (median %.4f ms) and so have the frame that held it and the frames without one"), *Label, OutRun.MedianLoopMs));
	return true;
}

void FNetPhysPerfResimSpec::RunResimCost(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, int32 NumBodies)
{
	using namespace UE::NetPhysics::Tests;

	/** At lag 15 the correction is deeper than the 32 frames the default latency setting of one second keeps at 30 steps a second, so that variant runs on two seconds: what a project with that round trip has to set. */
	const int32 Lags[] = { 3, 8, 15 };
	const float LatenciesMs[] = { 0.0f, 0.0f, 2000.0f };
	const int32 NumLags = UE_ARRAY_COUNT(Lags);
	for (int32 LagIndex = 0; LagIndex < NumLags; ++LagIndex)
	{
		FGridVariant Variant;
		Variant.NumBodies = NumBodies;
		Variant.LagFrames = Lags[LagIndex];
		Variant.LatencyMs = LatenciesMs[LagIndex];
		FGridRun Run;
		const bool bRan = RunGrid(Context, CaseId, Variant, FString::Printf(TEXT("Bodies%03d_Lag%02d"), NumBodies, Variant.LagFrames), Run);
		Fixture.TearDown();
		if (!bRan)
		{
			return;
		}
	}
}

void FNetPhysPerfResimSpec::RunBubbleGain(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, int32 NumBodies)
{
	using namespace UE::NetPhysics::Tests;

	/** The same scene and the same displacements with the bubble on and off. */
	FGridRun Runs[2];
	for (int32 RunIndex = 0; RunIndex < 2; ++RunIndex)
	{
		FGridVariant Variant;
		Variant.NumBodies = NumBodies;
		Variant.bBubble = RunIndex == 0;
		const bool bRan = RunGrid(Context, CaseId, Variant, FString::Printf(TEXT("Bodies%03d_%s"), NumBodies, Variant.bBubble ? TEXT("BubbleOn") : TEXT("BubbleOff")), Runs[RunIndex]);
		Fixture.TearDown();
		if (!bRan)
		{
			return;
		}
	}
	const FString Label = FString::Printf(TEXT("Bodies%03d"), NumBodies);
	LogCount(TEXT("BubbleBodyStepsSavedPercent"), Label, Runs[1].MeanFullBodySteps > 0.0 ? 100.0 * (1.0 - Runs[0].MeanFullBodySteps / Runs[1].MeanFullBodySteps) : 0.0);
	LogValue(*PerfStats::MakeWallKey(TEXT("BubbleResimLoopGain"), TEXT("RatioOfMedians"), Label), Runs[0].MedianLoopMs > 0.0 ? Runs[1].MedianLoopMs / Runs[0].MedianLoopMs : 0.0);
}

bool FNetPhysPerfResimSpec::RunCoalescingScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ECoalescingScene Scene, bool bCoalescing, bool bWriteHistory, FCoalescingRun& OutRun)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Resim.EnableAdaptiveCoalescing"), bCoalescing ? TEXT("1") : TEXT("0") });
	/** A ten-thousandth of a step: every resimulation projects over it after its first step and groups as much as it may, so the grouping does not depend on the machine. */
	Options.CVars.Add({ TEXT("p.Resim.CoalescingBudgetMultiplier"), TEXT("0.0001") });
	Options.CVars.Add({ TEXT("p.Resim.CoalescingAccurateHeadFrames"), TEXT("1") });
	Options.CVars.Add({ TEXT("p.Resim.MaxCoalesceMultiplier"), TEXT("3") });
	Options.CVars.Add({ TEXT("p.Resim.WriteCoalescedFrameHistory"), bWriteHistory ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	FNetPhysBodyId Judged;
	TArray<FNetPhysBodyId> RestingBodies;
	int32 NumResimsBefore = 0;
	int32 DisplaceFrame = 0;

	if (Scene == ECoalescingScene::Pawn)
	{
		Judged = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
		if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
		{
			return false;
		}
		const bool bControlled = Fixture.TickUntil([this, Judged]() { return Fixture.GetHost().IsPawnControlledByOwner(Judged); }, 120);
		if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
		{
			return false;
		}
		Fixture.TickPhysicsFrames(30);

		/** One engine frame is one physics step, so every step of the owner builds another input. */
		const int32 NumInputFrames = 50;
		const int32 DisplaceAtIndex = 25;
		for (int32 FrameIndex = 0; FrameIndex < NumInputFrames; ++FrameIndex)
		{
			if (FrameIndex == DisplaceAtIndex)
			{
				NumResimsBefore = Recorder.NumResims(OwnerWorld);
				DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
				Fixture.DisplaceOnClient(Judged, OwnerClient, FVector(0.0, 50.0, 0.0));
			}
			Host.SetPawnMoveInput(Judged, FVector2D(GetSawtoothMove(FrameIndex), 0.0));
			Fixture.TickFrames(1);
		}
		Host.SetPawnMoveInput(Judged, FVector2D::ZeroVector);
		Fixture.TickPhysicsFrames(NumFramesKept - (NumInputFrames - DisplaceAtIndex));
	}
	else
	{
		FNetPhysBodyParams BodyParams;
		BodyParams.Location = FVector(0.0, 0.0, 300.0);
		BodyParams.bEnableGravity = false;
		BodyParams.LinearDamping = 0.0f;
		Judged = Host.SpawnBody(BodyParams);
		if (Scene == ECoalescingScene::FreeBodyAmongBodies)
		{
			/** Beside the free body's path and under it: nothing touches it. */
			const int32 NumColumns = 10;
			for (int32 BodyIndex = 0; BodyIndex < NumRestingBodies; ++BodyIndex)
			{
				FNetPhysBodyParams RestingParams;
				RestingParams.Location = FVector(GridSpacingCm * static_cast<double>(BodyIndex % NumColumns), 500.0 + GridSpacingCm * static_cast<double>(BodyIndex / NumColumns), Host.GetBodyHalfHeight() + 1.0);
				RestingBodies.Add(Host.SpawnBody(RestingParams));
			}
		}
		if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated(600))
		{
			return false;
		}
		Fixture.TickPhysicsFrames(30);

		/** The acceleration starts at a server frame no world has simulated yet and lasts past everything the case reads. */
		const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30;
		FNetPhysScriptedForce Push;
		Push.BodyIndex = Judged.Index;
		Push.Acceleration = FVector(600.0, 0.0, 0.0);
		Push.StartServerFrame = ScriptStartFrame;
		Push.EndServerFrame = ScriptStartFrame + 150;
		Recorder.AddScriptedForce(Push);
		Fixture.TickPhysicsFrames(50);

		NumResimsBefore = Recorder.NumResims(OwnerWorld);
		DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
		Fixture.DisplaceOnClient(Judged, OwnerClient, FVector(0.0, 50.0, 0.0));
		Fixture.TickPhysicsFrames(NumFramesKept);
	}

	const int32 NumResimsAfter = Recorder.NumResims(OwnerWorld);
	OutRun.NumResims = NumResimsAfter - NumResimsBefore;
	for (int32 ResimIndex = NumResimsBefore; ResimIndex < NumResimsAfter; ++ResimIndex)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, ResimIndex);
		const int32 NumFrames = Resim.HeadLocalFrame != INDEX_NONE ? Resim.HeadLocalFrame - Resim.StartLocalFrame : 0;
		OutRun.TotalResimFrames += NumFrames;
		OutRun.TotalResimSteps += Resim.NumSteps;
		OutRun.TotalLoopMs += Resim.Seconds * 1000.0;
		if (ResimIndex == NumResimsBefore)
		{
			OutRun.FirstResimStartOffset = Resim.StartServerFrame - DisplaceFrame;
			OutRun.FirstResimFrames = NumFrames;
			OutRun.FirstResimSteps = Resim.NumSteps;
			OutRun.FirstLoopMs = Resim.Seconds * 1000.0;
		}
	}

	/** A coalesced step's row carries the frame the step ends on and the state it starts from; only a forward row is the body at its own frame. */
	for (int32 FrameIndex = 0; FrameIndex < NumFramesKept; ++FrameIndex)
	{
		FNetPhysStateRow Row;
		const bool bHasRow = Recorder.FindStateInPass(OwnerWorld, Judged.Index, DisplaceFrame + FrameIndex, 0, Row);
		OutRun.OwnerPositions.Add(Row.Position);
		OutRun.OwnerHasPosition.Add(bHasRow);
	}

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Judged.Index);
	int32 NumFramesWithBoth = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Judged.Index, LatestServerFrame - 4, LatestServerFrame, ENetPhysPass::First, NumFramesWithBoth);
	OutRun.ErrorToServerCm = NumFramesWithBoth > 0 ? ErrorCm : TNumericLimits<double>::Max();
	for (int32 BodyIndex = 0; BodyIndex < RestingBodies.Num(); ++BodyIndex)
	{
		int32 NumRestingFrames = 0;
		const double RestingErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, RestingBodies[BodyIndex].Index, LatestServerFrame - 4, LatestServerFrame, ENetPhysPass::First, NumRestingFrames);
		OutRun.RestingBodiesErrorCm = FMath::Max(OutRun.RestingBodiesErrorCm, NumRestingFrames > 0 ? RestingErrorCm : TNumericLimits<double>::Max());
	}
	return true;
}

double FNetPhysPerfResimSpec::MeasureEndDifference(const FCoalescingRun& Run, const FCoalescingRun& Reference, int32& OutNumFramesWithBoth)
{
	OutNumFramesWithBoth = 0;
	double DifferenceCm = 0.0;
	const int32 FromIndex = Run.FirstResimStartOffset + Run.FirstResimFrames;
	for (int32 FrameIndex = FromIndex; FrameIndex < FromIndex + NumFramesCompared; ++FrameIndex)
	{
		if (Run.OwnerHasPosition.IsValidIndex(FrameIndex) && Reference.OwnerHasPosition.IsValidIndex(FrameIndex) && Run.OwnerHasPosition[FrameIndex] && Reference.OwnerHasPosition[FrameIndex])
		{
			++OutNumFramesWithBoth;
			DifferenceCm = FMath::Max(DifferenceCm, FVector::Dist(Run.OwnerPositions[FrameIndex], Reference.OwnerPositions[FrameIndex]));
		}
	}
	return DifferenceCm;
}

void FNetPhysPerfResimSpec::RunCoalescingGain(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, ECoalescingScene Scene, const TCHAR* SceneLabel)
{
	using namespace UE::NetPhysics::Tests;

	/** Index 0 without coalescing, 1 with it as the engine has it, 2 with it and the history of the coalesced frames written. Each setting runs the scene NumCoalescingRepeats times on a new fixture, for the real times; the counts of the first run are the ones reported. */
	static const TCHAR* const SettingLabels[] = { TEXT("CoalescingOff"), TEXT("CoalescingOn"), TEXT("CoalescingOnHistoryWritten") };
	const int32 ExactIndex = 0;
	FCoalescingRun First[NumCoalescingSettings];
	PerfStats::FWallSamples FirstLoopMs[NumCoalescingSettings];
	PerfStats::FWallSamples TotalLoopMs[NumCoalescingSettings];
	bool bRepeatable = true;
	for (int32 RepeatIndex = 0; RepeatIndex < NumCoalescingRepeats; ++RepeatIndex)
	{
		for (int32 SettingIndex = 0; SettingIndex < NumCoalescingSettings; ++SettingIndex)
		{
			FCoalescingRun Run;
			const bool bRan = RunCoalescingScene(Context, Scene, /*bCoalescing*/ SettingIndex != ExactIndex, /*bWriteHistory*/ SettingIndex == 2, Run);
			Fixture.TearDown();
			if (!bRan)
			{
				return;
			}
			FirstLoopMs[SettingIndex].Add(Run.FirstLoopMs);
			TotalLoopMs[SettingIndex].Add(Run.TotalLoopMs);
			if (RepeatIndex == 0)
			{
				First[SettingIndex] = MoveTemp(Run);
				continue;
			}
			const FCoalescingRun& Reference = First[SettingIndex];
			bRepeatable &= Run.NumResims == Reference.NumResims && Run.FirstResimFrames == Reference.FirstResimFrames && Run.FirstResimSteps == Reference.FirstResimSteps
				&& Run.TotalResimSteps == Reference.TotalResimSteps && Run.ErrorToServerCm == Reference.ErrorToServerCm;
		}
	}
	const FCoalescingRun& Exact = First[ExactIndex];

	const FString SceneName(SceneLabel);
	bool bScript = Exact.NumResims >= 1 && Exact.FirstResimFrames >= 5 && Exact.FirstResimSteps == Exact.FirstResimFrames;
	bool bMeasured = true;
	FString ScriptText;
	for (int32 SettingIndex = 0; SettingIndex < NumCoalescingSettings; ++SettingIndex)
	{
		const FCoalescingRun& Run = First[SettingIndex];
		const FString Label = FString::Printf(TEXT("%s_%s"), SceneLabel, SettingLabels[SettingIndex]);
		/** Deterministic: the first resimulation, and every resimulation of the owner over the frames kept after the displacement. */
		LogCount(TEXT("Resims"), Label, Run.NumResims);
		LogCount(TEXT("FirstResimFrames"), Label, Run.FirstResimFrames);
		LogCount(TEXT("FirstResimSteps"), Label, Run.FirstResimSteps);
		LogCount(TEXT("AllResimsFrames"), Label, Run.TotalResimFrames);
		LogCount(TEXT("AllResimsSteps"), Label, Run.TotalResimSteps);
		LogCount(TEXT("ErrorToServerCm"), Label, Run.ErrorToServerCm);
		if (Scene == ECoalescingScene::FreeBodyAmongBodies)
		{
			LogCount(TEXT("RestingBodiesErrorToServerCm"), Label, Run.RestingBodiesErrorCm);
		}
		LogWall(TEXT("FirstResimLoopMs"), Label, FirstLoopMs[SettingIndex]);
		LogWall(TEXT("AllResimsLoopMs"), Label, TotalLoopMs[SettingIndex]);
		bMeasured &= FirstLoopMs[SettingIndex].GetMin() > 0.0;
		ScriptText += FString::Printf(TEXT(" %s: %d resimulations, the first of %d frames in %d steps starting %d frames after the displaced one;"), SettingLabels[SettingIndex], Run.NumResims, Run.FirstResimFrames, Run.FirstResimSteps, Run.FirstResimStartOffset);
		if (SettingIndex == ExactIndex)
		{
			continue;
		}

		/** Against the run without coalescing: steps saved, the end error, and the real time. */
		int32 NumFramesWithBoth = 0;
		const double EndDifferenceCm = MeasureEndDifference(Run, Exact, NumFramesWithBoth);
		LogCount(TEXT("FirstResimStepsSaved"), Label, Run.FirstResimFrames - Run.FirstResimSteps);
		LogCount(TEXT("AllResimsStepsSaved"), Label, Exact.TotalResimSteps - Run.TotalResimSteps);
		LogCount(TEXT("EndDifferenceCm"), Label, EndDifferenceCm);
		LogCount(TEXT("EndDifferenceFrames"), Label, NumFramesWithBoth);
		LogValue(*PerfStats::MakeWallKey(TEXT("FirstResimLoopGain"), TEXT("RatioOfMedians"), Label), FirstLoopMs[SettingIndex].GetMedian() > 0.0 ? FirstLoopMs[ExactIndex].GetMedian() / FirstLoopMs[SettingIndex].GetMedian() : 0.0);
		LogValue(*PerfStats::MakeWallKey(TEXT("AllResimsLoopGain"), TEXT("RatioOfMedians"), Label), TotalLoopMs[SettingIndex].GetMedian() > 0.0 ? TotalLoopMs[ExactIndex].GetMedian() / TotalLoopMs[SettingIndex].GetMedian() : 0.0);
		bScript &= Run.NumResims >= 1 && Run.FirstResimFrames == Exact.FirstResimFrames && Run.FirstResimStartOffset == Exact.FirstResimStartOffset && Run.FirstResimSteps < Run.FirstResimFrames && NumFramesWithBoth >= NumFramesCompared - 10;
		ScriptText += FString::Printf(TEXT(" %d frames after it to compare;"), NumFramesWithBoth);
	}

	Check(*FString::Printf(TEXT("%s.Script"), CaseId), bScript,
		FString::Printf(TEXT("%s:%s expected the same frames resimulated first in every setting, a step per frame without coalescing, fewer steps than frames with it, and at least %d frames to compare"), *SceneName, *ScriptText, NumFramesCompared - 10));
	Check(*FString::Printf(TEXT("%s.Repeatable"), CaseId), bRepeatable, FString::Printf(TEXT("the %d runs of each setting counted the same resimulations, frames and steps and ended at the same distance from the server"), NumCoalescingRepeats));
	Check(*FString::Printf(TEXT("%s.Measured"), CaseId), bMeasured,
		FString::Printf(TEXT("the first resimulation of every run has a real time (median %.4f ms without coalescing, %.4f ms with it)"), FirstLoopMs[ExactIndex].GetMedian(), FirstLoopMs[1].GetMedian()));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
