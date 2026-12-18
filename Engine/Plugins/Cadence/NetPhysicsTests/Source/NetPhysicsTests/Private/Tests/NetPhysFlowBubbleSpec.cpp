// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Bubble: which bodies a client resimulates and which it freezes when a correction of one body starts a bubble resimulation. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowBubbleSpec, "Flow.Bubble", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** The console variables of one bubble case. */
	struct FBubbleSettings
	{
		bool bBubble = true;
		int32 FreezeMode = 1;
		int32 MaxGrowthTries = 3;
		bool bIncludeKinematic = false;
	};

	/** What the rows of one body say about one resimulation of the owner. */
	struct FBodyInResim
	{
		int32 NumRows = 0;
		int32 NumFullResim = 0;
		int32 NumFrozen = 0;
		int32 NumKinematic = 0;
		int32 NumStatic = 0;
		/** Rows whose pose and velocities are not bit for bit those of the body's row at the first forward step after the resimulation. */
		int32 NumDifferentFromHead = 0;
	};

	UE::NetPhysics::Tests::FNetPhysFixtureOptions MakeBubbleOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FBubbleSettings& Settings) const;
	/** Moves the body 50 cm on the owner, ticks until the correction is over and returns the one resimulation it caused; false, with a failed check, when it was not exactly one. */
	bool CorrectOnOwner(const TCHAR* CheckId, UE::NetPhysics::Tests::FNetPhysBodyId Body, const FVector& Displacement, UE::NetPhysics::Tests::FNetPhysResimRow& OutResim, int32& OutPass, int32& OutDisplaceFrame);
	FBodyInResim ReadBodyInResim(UE::NetPhysics::Tests::FNetPhysBodyId Body, const UE::NetPhysics::Tests::FNetPhysResimRow& Resim, int32 Pass) const;
	/** The largest distance of the body on the owner from the server's at the same server frame over the last frames both recorded; a huge value without a common frame. */
	double MeasureOwnerErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body) const;

	/** BUB-01: body A corrected, body B drifting 20 m away. */
	void RunFarBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bBubble);
	/** BUB-02: body A corrected at the head of a row of bodies 2 cm apart; checks which of them are resimulated. */
	void RunChain(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, const FBubbleSettings& Settings, bool bKinematicFirstLink, int32 NumLinksExpectedInBubble);
	/** BUB-03: a pawn with held input 20 m from body A; the pawn itself or body A is corrected. */
	void RunPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCorrectPawn, bool bBubble);
	/** BUB-04: body A corrected on top of body C; returns false when the scene did not run. */
	bool RunStack(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bBubble, FVector& OutTopOffset, FVector& OutBottomOffset, double& OutTopErrorCm, double& OutBottomErrorCm, bool& bOutBottomResimulated);
	/** BUB-05: what a sim callback that asks each particle whether it is frozen sees in and outside a bubble resimulation. */
	void RunConsumerBranch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	static constexpr uint8 ResimTypeFull = 0;
	static constexpr uint8 ResimTypeFrozen = 2;
	/** Bodies this far apart overlap each other's bubble box, which is 10 cm thicker than the body, and nothing further along the row. */
	static constexpr double LinkSpacingCm = 102.0;
	static constexpr int32 NumLinks = 4;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowBubbleSpec)

void FNetPhysFlowBubbleSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("BUB-01 Body corrected with another far away"), [this, Context]()
		{
			RunFarBody(Context, /*bBubble*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("BUB-01"), { TEXT("BUB-01.2"), TEXT("BUB-01.3") }, [this, Context]()
		{
			RunFarBody(Context, /*bBubble*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("BUB-02a Chain of bodies, three growth passes"), [this, Context]()
		{
			RunChain(Context, TEXT("BUB-02a"), FBubbleSettings(), /*bKinematicFirstLink*/ false, /*NumLinksExpectedInBubble*/ 3);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("BUB-02b Chain of bodies, one growth pass"), [this, Context]()
		{
			FBubbleSettings Settings;
			Settings.MaxGrowthTries = 1;
			RunChain(Context, TEXT("BUB-02b"), Settings, /*bKinematicFirstLink*/ false, /*NumLinksExpectedInBubble*/ 1);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("BUB-02c Kinematic body in the chain, not included in the growth"), [this, Context]()
		{
			RunChain(Context, TEXT("BUB-02c"), FBubbleSettings(), /*bKinematicFirstLink*/ true, /*NumLinksExpectedInBubble*/ 1);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("BUB-02d Kinematic body in the chain, included in the growth"), [this, Context]()
		{
			FBubbleSettings Settings;
			Settings.bIncludeKinematic = true;
			RunChain(Context, TEXT("BUB-02d"), Settings, /*bKinematicFirstLink*/ true, /*NumLinksExpectedInBubble*/ 3);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("BUB-02e Chain of bodies, freeze mode 0"), [this, Context]()
		{
			FBubbleSettings Settings;
			Settings.FreezeMode = 0;
			RunChain(Context, TEXT("BUB-02e"), Settings, /*bKinematicFirstLink*/ false, /*NumLinksExpectedInBubble*/ 3);
		}, ENetPhysHostCapability::Body);

		const ENetPhysHostCapability PawnNeeds = ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn;

		Case(TEXT("BUB-03a Pawn outside the bubble"), [this, Context]()
		{
			RunPawn(Context, /*bCorrectPawn*/ false, /*bBubble*/ true);
		}, PawnNeeds);

		Control(TEXT("BUB-03a"), { TEXT("BUB-03a.2"), TEXT("BUB-03a.3") }, [this, Context]()
		{
			RunPawn(Context, /*bCorrectPawn*/ false, /*bBubble*/ false);
		}, PawnNeeds);

		Case(TEXT("BUB-03b Pawn inside the bubble"), [this, Context]()
		{
			RunPawn(Context, /*bCorrectPawn*/ true, /*bBubble*/ true);
		}, PawnNeeds);

		Case(TEXT("BUB-04 End state with the bubble on against off"), [this, Context]()
		{
			FVector TopOffsets[2];
			FVector BottomOffsets[2];
			double TopErrorsCm[2] = { 0.0, 0.0 };
			double BottomErrorsCm[2] = { 0.0, 0.0 };
			bool bBottomResimulated[2] = { false, false };
			if (!RunStack(Context, /*bBubble*/ true, TopOffsets[0], BottomOffsets[0], TopErrorsCm[0], BottomErrorsCm[0], bBottomResimulated[0]))
			{
				return;
			}
			Fixture.TearDown();
			if (!RunStack(Context, /*bBubble*/ false, TopOffsets[1], BottomOffsets[1], TopErrorsCm[1], BottomErrorsCm[1], bBottomResimulated[1]))
			{
				return;
			}
			Check(TEXT("BUB-04.1"), bBottomResimulated[0], TEXT("with the bubble on, the body under the corrected one is resimulated on every step of the resimulation: the bubble holds every interacting body"));
			const double TopDifferenceCm = FVector::Dist(TopOffsets[0], TopOffsets[1]);
			const double BottomDifferenceCm = FVector::Dist(BottomOffsets[0], BottomOffsets[1]);
			LogValue(TEXT("TopDifferenceCm"), TopDifferenceCm);
			LogValue(TEXT("BottomDifferenceCm"), BottomDifferenceCm);
			Check(TEXT("BUB-04.2"), TopDifferenceCm <= ToleranceCm && BottomDifferenceCm <= ToleranceCm,
				FString::Printf(TEXT("55 frames after the correction the owner has the corrected body %.3f cm and the body under it %.3f cm from where it has them with the bubble off; tolerance %.1f cm"), TopDifferenceCm, BottomDifferenceCm, ToleranceCm));
			Check(TEXT("BUB-04.3"), TopErrorsCm[0] <= ToleranceCm && BottomErrorsCm[0] <= ToleranceCm && TopErrorsCm[1] <= ToleranceCm && BottomErrorsCm[1] <= ToleranceCm,
				FString::Printf(TEXT("the owner is %.3f and %.3f cm from the server with the bubble on, %.3f and %.3f cm with it off (corrected body, body under it); tolerance %.1f cm"), TopErrorsCm[0], BottomErrorsCm[0], TopErrorsCm[1], BottomErrorsCm[1], ToleranceCm));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("BUB-05.ByBehaviour A callback that tests for frozen particles"), [this, Context]()
		{
			RunConsumerBranch(Context);
		}, ENetPhysHostCapability::Body);
	});
}

UE::NetPhysics::Tests::FNetPhysFixtureOptions FNetPhysFlowBubbleSpec::MakeBubbleOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FBubbleSettings& Settings) const
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Chaos.BubbleResim.Enable"), Settings.bBubble ? TEXT("1") : TEXT("0") });
	Options.CVars.Add({ TEXT("p.Chaos.BubbleResim.FreezeMode"), FString::FromInt(Settings.FreezeMode) });
	Options.CVars.Add({ TEXT("p.Chaos.BubbleResim.MaxNumTriesForResimBubbleGrowth"), FString::FromInt(Settings.MaxGrowthTries) });
	Options.CVars.Add({ TEXT("p.Chaos.BubbleResim.IncludeKinematicParticlesInBubbleGrowth"), Settings.bIncludeKinematic ? TEXT("1") : TEXT("0") });
	return Options;
}

bool FNetPhysFlowBubbleSpec::CorrectOnOwner(const TCHAR* CheckId, UE::NetPhysics::Tests::FNetPhysBodyId Body, const FVector& Displacement, UE::NetPhysics::Tests::FNetPhysResimRow& OutResim, int32& OutPass, int32& OutDisplaceFrame)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	OutDisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, Displacement);
	Fixture.TickPhysicsFrames(60);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	OutResim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	OutPass = NumResimsBefore + 1;
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("ResimSteps"), OutResim.NumSteps);
	const bool bComplete = OutResim.HeadLocalFrame != INDEX_NONE && OutResim.NumSteps >= 2;
	return Check(CheckId, NumResims == 1 && bComplete, FString::Printf(TEXT("the owner resimulated %d times for the body it moved %.0f cm, one expected; the first ran %d steps and ended at local frame %d"), NumResims, Displacement.Size(), OutResim.NumSteps, OutResim.HeadLocalFrame));
}

FNetPhysFlowBubbleSpec::FBodyInResim FNetPhysFlowBubbleSpec::ReadBodyInResim(UE::NetPhysics::Tests::FNetPhysBodyId Body, const UE::NetPhysics::Tests::FNetPhysResimRow& Resim, int32 Pass) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumFrames = Resim.HeadLocalFrame - Resim.StartLocalFrame;
	FNetPhysStateRow HeadRow;
	const bool bHasHeadRow = Recorder.FindState(OwnerWorld, Body.Index, Resim.StartServerFrame + NumFrames, ENetPhysPass::First, HeadRow);

	FBodyInResim Result;
	for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
	{
		FNetPhysStateRow Row;
		if (!Recorder.FindStateInPass(OwnerWorld, Body.Index, Resim.StartServerFrame + FrameIndex, Pass, Row))
		{
			continue;
		}
		++Result.NumRows;
		Result.NumFullResim += Row.ResimType == ResimTypeFull ? 1 : 0;
		Result.NumFrozen += Row.ResimType == ResimTypeFrozen ? 1 : 0;
		Result.NumKinematic += Row.bKinematic ? 1 : 0;
		Result.NumStatic += Row.bStatic ? 1 : 0;
		const bool bSameAsHead = bHasHeadRow && Row.Position == HeadRow.Position && Row.Rotation == HeadRow.Rotation && Row.LinearVelocity == HeadRow.LinearVelocity && Row.AngularVelocity == HeadRow.AngularVelocity;
		Result.NumDifferentFromHead += bSameAsHead ? 0 : 1;
	}
	return Result;
}

double FNetPhysFlowBubbleSpec::MeasureOwnerErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body) const
{
	using namespace UE::NetPhysics::Tests;

	/** The server trails the owner, so the newest frames both have are the server's newest. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(OwnerClient), FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - 4, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	return NumFramesCompared > 0 ? ErrorCm : TNumericLimits<double>::Max();
}

void FNetPhysFlowBubbleSpec::RunFarBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bBubble)
{
	using namespace UE::NetPhysics::Tests;

	FBubbleSettings Settings;
	Settings.bBubble = bBubble;
	if (!Fixture.SetUp(*this, MakeBubbleOptions(Context, Settings)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams CorrectedParams;
	CorrectedParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Corrected = Host.SpawnBody(CorrectedParams);

	/** The far body drifts 1 cm a frame, so a frame it is rewound to shows as another place than the one it is frozen in. */
	const FVector DriftVelocity(0.0, 30.0, 0.0);
	FNetPhysBodyParams FarParams;
	FarParams.Location = FVector(0.0, 2000.0, Host.GetBodyHalfHeight() + 1.0);
	FarParams.bEnableGravity = false;
	FarParams.LinearDamping = 0.0f;
	const FNetPhysBodyId Far = Host.SpawnBody(FarParams);

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);

	/** One frame of push on the same server frame in every world, so the far body drifts in step everywhere and has nothing of its own to be corrected for. */
	const int32 DriftStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30;
	FNetPhysScriptedForce Drift;
	Drift.BodyIndex = Far.Index;
	Drift.Acceleration = DriftVelocity / Fixture.GetStepSeconds();
	Drift.StartServerFrame = DriftStartFrame;
	Drift.EndServerFrame = DriftStartFrame + 1;
	Fixture.GetRecorder().AddScriptedForce(Drift);
	Fixture.TickPhysicsFrames(90);

	FNetPhysResimRow Resim;
	int32 Pass = 0;
	int32 DisplaceFrame = 0;
	if (!CorrectOnOwner(TEXT("BUB-01.1"), Corrected, FVector(50.0, 0.0, 0.0), Resim, Pass, DisplaceFrame))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumFrames = Resim.HeadLocalFrame - Resim.StartLocalFrame;

	const FBodyInResim CorrectedInResim = ReadBodyInResim(Corrected, Resim, Pass);
	const FBodyInResim FarInResim = ReadBodyInResim(Far, Resim, Pass);
	LogValue(TEXT("FarRowsInResim"), FarInResim.NumRows);
	LogValue(TEXT("FarRowsFrozen"), FarInResim.NumFrozen);
	LogValue(TEXT("FarRowsDifferentFromHead"), FarInResim.NumDifferentFromHead);
	Check(TEXT("BUB-01.2"), FarInResim.NumRows == Resim.NumSteps && FarInResim.NumFrozen == Resim.NumSteps && FarInResim.NumKinematic == Resim.NumSteps && CorrectedInResim.NumFullResim == Resim.NumSteps,
		FString::Printf(TEXT("over the %d steps of the resimulation the far body is frozen on %d and kinematic on %d of its %d rows, expected every one; the corrected body is fully resimulated on %d"),
			Resim.NumSteps, FarInResim.NumFrozen, FarInResim.NumKinematic, FarInResim.NumRows, CorrectedInResim.NumFullResim));
	Check(TEXT("BUB-01.3"), FarInResim.NumRows > 0 && FarInResim.NumDifferentFromHead == 0,
		FString::Printf(TEXT("on %d of its %d rows in the resimulation the far body's pose or velocity is not bit for bit what it is at the first step after the resimulation, expected none: the resimulation neither rewinds nor moves it"), FarInResim.NumDifferentFromHead, FarInResim.NumRows));

	/** The far body goes on from where it was: the step out of the resimulation moves it as every forward step does. */
	FNetPhysStateRow BeforeRow;
	FNetPhysStateRow HeadRow;
	const int32 HeadServerFrame = Resim.StartServerFrame + NumFrames;
	const bool bHasRows = Recorder.FindState(OwnerWorld, Far.Index, HeadServerFrame - 1, ENetPhysPass::First, BeforeRow) && Recorder.FindState(OwnerWorld, Far.Index, HeadServerFrame, ENetPhysPass::First, HeadRow);
	const FVector ExpectedStep = DriftVelocity * Fixture.GetStepSeconds();
	const double StepErrorCm = bHasRows ? FVector::Dist(HeadRow.Position - BeforeRow.Position, ExpectedStep) : TNumericLimits<double>::Max();
	Check(TEXT("BUB-01.4"), StepErrorCm <= 1.0e-3, FString::Printf(TEXT("across the resimulation the far body's forward step differs from its drift of %.3f cm a frame by %.6f cm, expected under 0.001"), ExpectedStep.Size(), StepErrorCm));

	const double CorrectedErrorCm = MeasureOwnerErrorNow(Corrected);
	LogValue(TEXT("CorrectedErrorCm"), CorrectedErrorCm);
	Check(TEXT("BUB-01.5"), CorrectedErrorCm <= ToleranceCm, FString::Printf(TEXT("the corrected body on the owner is %.3f cm from the server's at the same server frame; tolerance %.1f cm"), CorrectedErrorCm, ToleranceCm));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

void FNetPhysFlowBubbleSpec::RunChain(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, const FBubbleSettings& Settings, bool bKinematicFirstLink, int32 NumLinksExpectedInBubble)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeBubbleOptions(Context, Settings)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams CorrectedParams;
	CorrectedParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Corrected = Host.SpawnBody(CorrectedParams);
	FNetPhysBodyId Links[NumLinks];
	for (int32 LinkIndex = 0; LinkIndex < NumLinks; ++LinkIndex)
	{
		FNetPhysBodyParams LinkParams;
		LinkParams.Location = FVector(LinkSpacingCm * (LinkIndex + 1), 0.0, Host.GetBodyHalfHeight() + 1.0);
		LinkParams.bSimulatePhysics = !(bKinematicFirstLink && LinkIndex == 0);
		Links[LinkIndex] = Host.SpawnBody(LinkParams);
	}
	FNetPhysBodyParams FarParams;
	FarParams.Location = FVector(0.0, 2000.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Far = Host.SpawnBody(FarParams);

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	/** Moved across the row, so the corrected body touches no link while it is out of place. */
	FNetPhysResimRow Resim;
	int32 Pass = 0;
	int32 DisplaceFrame = 0;
	const FString SetupCheckId = FString::Printf(TEXT("%s.1"), CaseId);
	if (!CorrectOnOwner(*SetupCheckId, Corrected, FVector(0.0, 50.0, 0.0), Resim, Pass, DisplaceFrame))
	{
		return;
	}

	const FBodyInResim CorrectedInResim = ReadBodyInResim(Corrected, Resim, Pass);
	const FBodyInResim FarInResim = ReadBodyInResim(Far, Resim, Pass);
	int32 NumLinksInBubble = 0;
	int32 NumLinksInBubbleInOrder = 0;
	int32 NumLinksMixed = 0;
	int32 NumFrozenLinkRows = 0;
	int32 NumFrozenLinkRowsKinematic = 0;
	int32 NumFrozenLinkRowsStatic = 0;
	for (int32 LinkIndex = 0; LinkIndex < NumLinks; ++LinkIndex)
	{
		const FBodyInResim LinkInResim = ReadBodyInResim(Links[LinkIndex], Resim, Pass);
		const bool bInBubble = LinkInResim.NumRows == Resim.NumSteps && LinkInResim.NumFullResim == Resim.NumSteps;
		const bool bFrozen = LinkInResim.NumRows == Resim.NumSteps && LinkInResim.NumFrozen == Resim.NumSteps;
		NumLinksInBubble += bInBubble ? 1 : 0;
		NumLinksInBubbleInOrder += (bInBubble && NumLinksInBubbleInOrder == LinkIndex) ? 1 : 0;
		NumLinksMixed += (bInBubble || bFrozen) ? 0 : 1;
		if (bFrozen)
		{
			NumFrozenLinkRows += LinkInResim.NumRows;
			NumFrozenLinkRowsKinematic += LinkInResim.NumKinematic;
			NumFrozenLinkRowsStatic += LinkInResim.NumStatic;
		}
	}
	LogValue(TEXT("LinksInBubble"), NumLinksInBubble);
	LogValue(TEXT("LinksNeitherInNorFrozen"), NumLinksMixed);

	const FString MembersCheckId = FString::Printf(TEXT("%s.2"), CaseId);
	Check(*MembersCheckId, CorrectedInResim.NumFullResim == Resim.NumSteps && NumLinksInBubble == NumLinksExpectedInBubble && NumLinksInBubbleInOrder == NumLinksExpectedInBubble && NumLinksMixed == 0,
		FString::Printf(TEXT("of the %d bodies in a row behind the corrected one, %d are resimulated on every step (%d of them the nearest ones), expected the nearest %d; %d are neither resimulated nor frozen throughout; the corrected body is resimulated on %d of %d steps"),
			NumLinks, NumLinksInBubble, NumLinksInBubbleInOrder, NumLinksExpectedInBubble, NumLinksMixed, CorrectedInResim.NumFullResim, Resim.NumSteps));

	const FString FarCheckId = FString::Printf(TEXT("%s.3"), CaseId);
	Check(*FarCheckId, FarInResim.NumRows == Resim.NumSteps && FarInResim.NumFrozen == Resim.NumSteps, FString::Printf(TEXT("the body 20 m away is frozen on %d of its %d rows in the resimulation of %d steps, expected every one"), FarInResim.NumFrozen, FarInResim.NumRows, Resim.NumSteps));

	/** Freeze mode 1 makes a frozen body kinematic for the resimulation, freeze mode 0 static. */
	const int32 NumFrozenRows = NumFrozenLinkRows + FarInResim.NumRows;
	const int32 NumFrozenRowsKinematic = NumFrozenLinkRowsKinematic + FarInResim.NumKinematic;
	const int32 NumFrozenRowsStatic = NumFrozenLinkRowsStatic + FarInResim.NumStatic;
	const bool bFrozenAsSet = Settings.FreezeMode == 0 ? (NumFrozenRowsStatic == NumFrozenRows && NumFrozenRowsKinematic == 0) : (NumFrozenRowsKinematic == NumFrozenRows && NumFrozenRowsStatic == 0);
	const FString FreezeCheckId = FString::Printf(TEXT("%s.4"), CaseId);
	Check(*FreezeCheckId, NumFrozenRows > 0 && bFrozenAsSet, FString::Printf(TEXT("with freeze mode %d, of the %d rows of frozen bodies in the resimulation %d are kinematic and %d static, expected all %s"), Settings.FreezeMode, NumFrozenRows, NumFrozenRowsKinematic, NumFrozenRowsStatic, Settings.FreezeMode == 0 ? TEXT("static") : TEXT("kinematic")));

	/** After the resimulation every body is what it was: none stays frozen. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 HeadServerFrame = Resim.StartServerFrame + (Resim.HeadLocalFrame - Resim.StartLocalFrame);
	int32 NumLeftFrozen = 0;
	for (int32 LinkIndex = 0; LinkIndex < NumLinks; ++LinkIndex)
	{
		FNetPhysStateRow HeadRow;
		const bool bHasRow = Recorder.FindState(OwnerWorld, Links[LinkIndex].Index, HeadServerFrame + 1, ENetPhysPass::First, HeadRow);
		const bool bShouldBeKinematic = bKinematicFirstLink && LinkIndex == 0;
		NumLeftFrozen += (bHasRow && HeadRow.bKinematic == bShouldBeKinematic && !HeadRow.bStatic) ? 0 : 1;
	}
	FNetPhysStateRow FarHeadRow;
	const bool bFarRestored = Recorder.FindState(OwnerWorld, Far.Index, HeadServerFrame + 1, ENetPhysPass::First, FarHeadRow) && !FarHeadRow.bKinematic && !FarHeadRow.bStatic;
	const FString RestoredCheckId = FString::Printf(TEXT("%s.5"), CaseId);
	Check(*RestoredCheckId, NumLeftFrozen == 0 && bFarRestored, FString::Printf(TEXT("on the second step after the resimulation %d of the %d bodies in the row are not dynamic or kinematic as they were spawned, expected none; the far body is dynamic again: %d"), NumLeftFrozen, NumLinks, bFarRestored ? 1 : 0));

	const double CorrectedErrorCm = MeasureOwnerErrorNow(Corrected);
	LogValue(TEXT("CorrectedErrorCm"), CorrectedErrorCm);
	const FString ErrorCheckId = FString::Printf(TEXT("%s.6"), CaseId);
	Check(*ErrorCheckId, CorrectedErrorCm <= ToleranceCm, FString::Printf(TEXT("the corrected body on the owner is %.3f cm from the server's at the same server frame; tolerance %.1f cm"), CorrectedErrorCm, ToleranceCm));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

void FNetPhysFlowBubbleSpec::RunPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCorrectPawn, bool bBubble)
{
	using namespace UE::NetPhysics::Tests;

	FBubbleSettings Settings;
	Settings.bBubble = bBubble;
	if (!Fixture.SetUp(*this, MakeBubbleOptions(Context, Settings)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 2000.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);
	/** A light held input: the pawn has input and state to apply on every frame and stays far from the body. */
	const float HeldMove = 0.05f;
	Host.SetPawnMoveInput(Pawn, FVector2D(HeldMove, 0.0));
	Fixture.TickPhysicsFrames(30);

	const TCHAR* SetupCheckId = bCorrectPawn ? TEXT("BUB-03b.1") : TEXT("BUB-03a.1");
	FNetPhysResimRow Resim;
	int32 Pass = 0;
	int32 DisplaceFrame = 0;
	if (!CorrectOnOwner(SetupCheckId, bCorrectPawn ? Pawn : Body, FVector(0.0, 50.0, 0.0), Resim, Pass, DisplaceFrame))
	{
		return;
	}

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	int32 NumApplyStates = 0;
	int32 NumApplyInputs = 0;
	int32 NumSimulates = 0;
	int32 NumApplyStatesOnFirstStep = 0;
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		if (!Row.bIsResim || Row.LocalFrame < Resim.StartLocalFrame || Row.LocalFrame >= Resim.HeadLocalFrame)
		{
			continue;
		}
		NumApplyStates += Row.Kind == ENetPhysPawnCallback::ApplyState ? 1 : 0;
		NumApplyInputs += Row.Kind == ENetPhysPawnCallback::ApplyInput ? 1 : 0;
		NumSimulates += Row.Kind == ENetPhysPawnCallback::Simulate ? 1 : 0;
		NumApplyStatesOnFirstStep += (Row.Kind == ENetPhysPawnCallback::ApplyState && Row.LocalFrame == Resim.StartLocalFrame) ? 1 : 0;
	}
	const FBodyInResim PawnInResim = ReadBodyInResim(Pawn, Resim, Pass);
	LogValue(TEXT("PawnApplyStatesInResim"), NumApplyStates);
	LogValue(TEXT("PawnApplyInputsInResim"), NumApplyInputs);
	LogValue(TEXT("PawnSimulatesInResim"), NumSimulates);

	if (bCorrectPawn)
	{
		Check(TEXT("BUB-03b.2"), PawnInResim.NumFullResim == Resim.NumSteps, FString::Printf(TEXT("the corrected pawn is fully resimulated on %d of the %d steps of its resimulation"), PawnInResim.NumFullResim, Resim.NumSteps));
		Check(TEXT("BUB-03b.3"), NumApplyStates == 1 && NumApplyStatesOnFirstStep == 1 && NumApplyInputs == Resim.NumSteps && NumSimulates == Resim.NumSteps,
			FString::Printf(TEXT("inside the bubble the pawn has the full flow of a resimulation: %d states applied (%d on the first step), expected one on the first step; %d inputs applied and %d steps simulated, expected one each on every one of the %d steps"),
				NumApplyStates, NumApplyStatesOnFirstStep, NumApplyInputs, NumSimulates, Resim.NumSteps));
	}
	else
	{
		Check(TEXT("BUB-03a.2"), PawnInResim.NumRows == Resim.NumSteps && PawnInResim.NumFrozen == Resim.NumSteps, FString::Printf(TEXT("the pawn 20 m from the corrected body is frozen on %d of its %d rows in the resimulation of %d steps, expected every one"), PawnInResim.NumFrozen, PawnInResim.NumRows, Resim.NumSteps));
		Check(TEXT("BUB-03a.3"), NumApplyStates == 0 && NumApplyInputs == 0, FString::Printf(TEXT("outside the bubble the pawn had %d states and %d inputs applied in the resimulation, expected none"), NumApplyStates, NumApplyInputs));
	}

	const double PawnErrorCm = MeasureOwnerErrorNow(Pawn);
	const double BodyErrorCm = MeasureOwnerErrorNow(Body);
	LogValue(TEXT("PawnErrorCm"), PawnErrorCm);
	LogValue(TEXT("BodyErrorCm"), BodyErrorCm);
	const TCHAR* ErrorCheckId = bCorrectPawn ? TEXT("BUB-03b.4") : TEXT("BUB-03a.4");
	Check(ErrorCheckId, PawnErrorCm <= ToleranceCm && BodyErrorCm <= ToleranceCm, FString::Printf(TEXT("on the owner the pawn is %.3f cm and the body %.3f cm from the server's at the same server frame; tolerance %.1f cm"), PawnErrorCm, BodyErrorCm, ToleranceCm));

	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		if (Row.ServerFrame >= DisplaceFrame)
		{
			RecorderHash.Add(static_cast<int32>(Row.Kind));
			RecorderHash.Add(Row.ServerFrame - DisplaceFrame);
			RecorderHash.Add(Row.Pass);
			RecorderHash.Add(static_cast<double>(Row.Value));
		}
	}
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, DisplaceFrame);
}

bool FNetPhysFlowBubbleSpec::RunStack(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bBubble, FVector& OutTopOffset, FVector& OutBottomOffset, double& OutTopErrorCm, double& OutBottomErrorCm, bool& bOutBottomResimulated)
{
	using namespace UE::NetPhysics::Tests;

	FBubbleSettings Settings;
	Settings.bBubble = bBubble;
	if (!Fixture.SetUp(*this, MakeBubbleOptions(Context, Settings)))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const double HalfHeight = Host.GetBodyHalfHeight();
	const FVector BottomStart(0.0, 0.0, HalfHeight + 1.0);
	const FVector TopStart(0.0, 0.0, 3.0 * HalfHeight + 2.0);
	FNetPhysBodyParams BottomParams;
	BottomParams.Location = BottomStart;
	const FNetPhysBodyId Bottom = Host.SpawnBody(BottomParams);
	FNetPhysBodyParams TopParams;
	TopParams.Location = TopStart;
	const FNetPhysBodyId Top = Host.SpawnBody(TopParams);
	FNetPhysBodyParams FarParams;
	FarParams.Location = FVector(0.0, 2000.0, HalfHeight + 1.0);
	Host.SpawnBody(FarParams);

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	Fixture.TickPhysicsFrames(60);

	/** A quarter of the box's width: the top body stays on the bottom one while it is out of place, and their contact is what the resimulation replays. */
	FNetPhysResimRow Resim;
	int32 Pass = 0;
	int32 DisplaceFrame = 0;
	if (!CorrectOnOwner(TEXT("BUB-04.Setup"), Top, FVector(25.0, 0.0, 0.0), Resim, Pass, DisplaceFrame))
	{
		return false;
	}
	const FBodyInResim BottomInResim = ReadBodyInResim(Bottom, Resim, Pass);
	bOutBottomResimulated = BottomInResim.NumRows == Resim.NumSteps && BottomInResim.NumFullResim == Resim.NumSteps;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	FNetPhysStateRow TopRow;
	FNetPhysStateRow BottomRow;
	const bool bHasRows = Recorder.FindState(OwnerWorld, Top.Index, DisplaceFrame + 55, ENetPhysPass::Last, TopRow) && Recorder.FindState(OwnerWorld, Bottom.Index, DisplaceFrame + 55, ENetPhysPass::Last, BottomRow);
	if (!Check(TEXT("BUB-04.Setup"), bHasRows, TEXT("the owner recorded both bodies 55 frames after the correction")))
	{
		return false;
	}
	OutTopOffset = TopRow.Position - TopStart;
	OutBottomOffset = BottomRow.Position - BottomStart;
	OutTopErrorCm = MeasureOwnerErrorNow(Top);
	OutBottomErrorCm = MeasureOwnerErrorNow(Bottom);
	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
	return true;
}

void FNetPhysFlowBubbleSpec::RunConsumerBranch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeBubbleOptions(Context, FBubbleSettings())))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams CorrectedParams;
	CorrectedParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Corrected = Host.SpawnBody(CorrectedParams);
	FNetPhysBodyParams NeighbourParams;
	NeighbourParams.Location = FVector(LinkSpacingCm, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Neighbour = Host.SpawnBody(NeighbourParams);
	FNetPhysBodyParams FarParams;
	FarParams.Location = FVector(0.0, 2000.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Far = Host.SpawnBody(FarParams);

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const FNetPhysBodyId Bodies[] = { Corrected, Neighbour, Far };

	/** The recorder's sim callback is the consumer: on every step it reads each particle's resimulation type, the test a bubble-aware callback branches on. */
	FNetPhysResimRow Resim;
	int32 Pass = 0;
	int32 DisplaceFrame = 0;
	if (!CorrectOnOwner(TEXT("BUB-05.1"), Corrected, FVector(0.0, 50.0, 0.0), Resim, Pass, DisplaceFrame))
	{
		return;
	}
	const FBodyInResim CorrectedInResim = ReadBodyInResim(Corrected, Resim, Pass);
	const FBodyInResim NeighbourInResim = ReadBodyInResim(Neighbour, Resim, Pass);
	const FBodyInResim FarInResim = ReadBodyInResim(Far, Resim, Pass);
	const int32 NumBranchRunsForResimulated = (CorrectedInResim.NumRows - CorrectedInResim.NumFrozen) + (NeighbourInResim.NumRows - NeighbourInResim.NumFrozen);
	const int32 NumBranchRunsForFrozen = FarInResim.NumRows - FarInResim.NumFrozen;
	Check(TEXT("BUB-05.2"), NumBranchRunsForResimulated == 2 * Resim.NumSteps && NumBranchRunsForFrozen == 0 && FarInResim.NumRows == Resim.NumSteps,
		FString::Printf(TEXT("a callback that skips frozen particles in a resimulated step runs %d times for the two bodies in the bubble, expected once a step each over %d steps, and %d times for the body outside it, expected none"), NumBranchRunsForResimulated, Resim.NumSteps, NumBranchRunsForFrozen));

	/** Characterization: outside a resimulation every body reads as frozen once a bubble resimulation has run, so the test is only meaningful on a resimulated step. */
	const int32 HeadServerFrame = Resim.StartServerFrame + (Resim.HeadLocalFrame - Resim.StartLocalFrame);
	int32 NumForwardRows = 0;
	int32 NumForwardRowsFrozen = 0;
	for (int32 BodyIndex = 0; BodyIndex < UE_ARRAY_COUNT(Bodies); ++BodyIndex)
	{
		for (int32 ServerFrame = HeadServerFrame + 1; ServerFrame <= HeadServerFrame + 20; ++ServerFrame)
		{
			FNetPhysStateRow Row;
			if (Recorder.FindState(OwnerWorld, Bodies[BodyIndex].Index, ServerFrame, ENetPhysPass::First, Row) && Row.Pass == 0)
			{
				++NumForwardRows;
				NumForwardRowsFrozen += Row.ResimType == ResimTypeFrozen ? 1 : 0;
			}
		}
	}
	LogValue(TEXT("ForwardRowsAfterResim"), NumForwardRows);
	LogValue(TEXT("ForwardRowsReadingFrozen"), NumForwardRowsFrozen);
	Check(TEXT("BUB-05.3"), NumForwardRows == 60 && NumForwardRowsFrozen == NumForwardRows, FString::Printf(TEXT("on the 20 forward steps after the resimulation %d of the %d rows of the three bodies read as frozen, pinned at all of 60"), NumForwardRowsFrozen, NumForwardRows));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
