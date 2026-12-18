// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceSubsystem.h"
#include "GameFramework/PlayerController.h"
#include "Misc/AutomationTest.h"
#include "NetPhysCadenceCases.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Cadence: who owns a client's tick offset, and what a pawn's network physics component sees when Cadence stops, starts or changes its step in the middle of a session. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceSessionSpec, "Cadence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What a stretch of frames with changing input showed of the owner's pawn. */
	struct FStretch
	{
		int32 NumServerFrames = 0;
		int32 NumOwnInputs = 0;
		double MaxErrorCm = 0.0;
		int32 NumFramesCompared = 0;
		int32 NumOffsetChanges = 0;
		int32 MinLead = MAX_int32;
		int32 MaxLead = MIN_int32;
		int32 NumResims = 0;
	};

	void RunOffsetOwner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunBufferDriver(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunOffAndOn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunVeto(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunOtherStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunStepChange(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunSlowFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** Ticks NumFrames frames with changing input and reads what the last NumJudgedFrames server frames of them showed. */
	FStretch RunStretch(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumFrames, int32 NumJudgedFrames);
	void LogStretch(const TCHAR* Name, const FStretch& Stretch);
	bool IsEngagedNowhere() const;
	/** Clients whose own player controller says an external system owns its tick offset. */
	int32 CountExternallyDrivenClients() const;
	/** How every client ticks from the next frame on: a driver may give every client one frame time. */
	void SetClientTicking(int32 TicksPerFrame, float FrameSeconds);

	static constexpr int32 NumJudged = 30;
	/** The largest distance of the owner's pawn from the server's over a judged stretch with changing input: twice the 10 cm from which the engine corrects. */
	static constexpr double MaxPawnErrorCm = 20.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceSessionSpec)

void FNetPhysCadenceSessionSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	const TArray<FName> CadenceDrivers = CadenceCases::GetCadenceDrivers();
	ForEachHostAndDriverOf(CadenceDrivers, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-07a Who owns the tick offset of a client with a pawn"), [this, Context]()
		{
			RunOffsetOwner(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CAD-07b A networked physics driver sizes a client's tick offset buffer and then stops"), [this, Context]()
		{
			RunBufferDriver(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CAD-16a Cadence goes off and comes back in the middle of a session"), [this, Context]()
		{
			RunOffAndOn(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CAD-16b The server world is vetoed in the middle of a session"), [this, Context]()
		{
			RunVeto(Context);
		}, ENetPhysHostCapability::Pawn);
	});

	const TArray<FName> FixedDriver = CadenceCases::GetFixedDriver();
	ForEachHostAndDriverOf(FixedDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-17 A slow client frame of twelve steps"), [this, Context]()
		{
			RunSlowFrame(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CAD-30a A fixed step that is not the async step"), [this, Context]()
		{
			RunOtherStep(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CAD-30b The fixed step changes in the middle of a session"), [this, Context]()
		{
			RunStepChange(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

bool FNetPhysCadenceSessionSpec::IsEngagedNowhere() const
{
	bool bNowhere = true;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		bNowhere &= !UCadenceSubsystem::IsRunning(Fixture.GetWorld(WorldIndex));
	}
	return bNowhere;
}

int32 FNetPhysCadenceSessionSpec::CountExternallyDrivenClients() const
{
	int32 NumClients = 0;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		const APlayerController* PlayerController = Fixture.GetClientPlayerController(ClientIndex);
		NumClients += (PlayerController != nullptr && PlayerController->IsNetworkPhysicsTickOffsetExternallyDriven()) ? 1 : 0;
	}
	return NumClients;
}

void FNetPhysCadenceSessionSpec::SetClientTicking(int32 TicksPerFrame, float FrameSeconds)
{
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		const int32 ClientWorld = UE::NetPhysics::Tests::FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		Fixture.SetTickCadence(ClientWorld, TicksPerFrame, 1);
		Fixture.SetFrameSeconds(ClientWorld, FrameSeconds);
	}
}

FNetPhysCadenceSessionSpec::FStretch FNetPhysCadenceSessionSpec::RunStretch(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 NumFrames, int32 NumJudgedFrames)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	FStretch Stretch;
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const APlayerController* OwnerController = Fixture.GetClientPlayerController(OwnerClient);
	int32 LastOffset = OwnerController ? OwnerController->GetNetworkPhysicsTickOffset() : 0;
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		TickWithChangingInput(Fixture, Pawn, 1);
		const int32 Offset = OwnerController ? OwnerController->GetNetworkPhysicsTickOffset() : 0;
		Stretch.NumOffsetChanges += Offset != LastOffset ? 1 : 0;
		LastOffset = Offset;
		if (Index >= NumFrames - NumJudgedFrames)
		{
			const int32 Lead = Fixture.GetUpcomingServerFrame(OwnerWorld) - Fixture.GetUpcomingServerFrame(ServerWorld);
			Stretch.MinLead = FMath::Min(Stretch.MinLead, Lead);
			Stretch.MaxLead = FMath::Max(Stretch.MaxLead, Lead);
		}
	}
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 FromFrame = ToFrame - NumJudgedFrames + 1;
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Fixture.GetHost().GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Fixture.GetHost().GetPawnCallbackRows(Pawn, OwnerWorld);
	const FNetPhysInputComparison Comparison = CompareAppliedInputs(ServerRows, OwnerRows, FromFrame, ToFrame);
	Stretch.NumServerFrames = Comparison.NumServerFrames;
	Stretch.NumOwnInputs = Comparison.NumEqual;
	Stretch.MaxErrorCm = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, FromFrame, ToFrame, ENetPhysPass::Last, Stretch.NumFramesCompared);
	Stretch.NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	return Stretch;
}

void FNetPhysCadenceSessionSpec::LogStretch(const TCHAR* Name, const FStretch& Stretch)
{
	LogValue(*FString::Printf(TEXT("%s.OwnInputs"), Name), Stretch.NumOwnInputs);
	LogValue(*FString::Printf(TEXT("%s.ErrorCm"), Name), Stretch.MaxErrorCm);
	LogValue(*FString::Printf(TEXT("%s.OffsetChanges"), Name), Stretch.NumOffsetChanges);
	LogValue(*FString::Printf(TEXT("%s.MinLead"), Name), Stretch.MinLead);
	LogValue(*FString::Printf(TEXT("%s.MaxLead"), Name), Stretch.MaxLead);
	LogValue(*FString::Printf(TEXT("%s.Resims"), Name), Stretch.NumResims);
	RecorderHash.Add(Stretch.NumOwnInputs);
	RecorderHash.Add(Stretch.NumOffsetChanges);
	RecorderHash.Add(Stretch.MinLead);
	RecorderHash.Add(Stretch.MaxLead);
}

void FNetPhysCadenceSessionSpec::RunOffsetOwner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), FNetPhysPawnParams());
	if (!Pawn.IsValid())
	{
		return;
	}
	const bool bOwnsOffset = Fixture.GetDriverCapabilities().bOwnsTickOffset;
	const int32 ExpectedDriven = bOwnsOffset ? Fixture.NumClients() : 0;
	int32 NumFramesWithOtherOwner = 0;
	int32 NumFramesUnassigned = 0;
	const int32 NumFrames = 90;
	FStretch Stretch;
	for (int32 Index = 0; Index < 3; ++Index)
	{
		Stretch = RunStretch(Pawn, NumFrames / 3, NumJudged);
		NumFramesWithOtherOwner += CountExternallyDrivenClients() != ExpectedDriven ? 1 : 0;
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			NumFramesUnassigned += Fixture.IsTickOffsetAssigned(ClientIndex) ? 0 : 1;
		}
	}
	LogStretch(TEXT("Steady"), Stretch);
	Check(TEXT("CAD-07a.1"), NumFramesWithOtherOwner == 0,
		FString::Printf(TEXT("%d of %d clients have a tick offset an external system owns (read at three points of %d frames, %d of them otherwise); %d expected: %s"),
			CountExternallyDrivenClients(), Fixture.NumClients(), NumFrames, NumFramesWithOtherOwner, ExpectedDriven, bOwnsOffset ? TEXT("Cadence calibrates the offset under this driver") : TEXT("the player controller's own handshake calibrates it under this driver")));
	Check(TEXT("CAD-07a.2"), NumFramesUnassigned == 0 && Stretch.NumOffsetChanges == 0, FString::Printf(TEXT("a client was without a tick offset on %d reads and the owner's offset changed %d times over the last %d frames; assigned and steady expected"), NumFramesUnassigned, Stretch.NumOffsetChanges, NumFrames / 3));
	Check(TEXT("CAD-07a.3"), Stretch.NumServerFrames == NumJudged && Stretch.NumOwnInputs == NumJudged,
		FString::Printf(TEXT("over the last %d server frames the server applied an input on %d and %d of them are the input the owner built for that frame; every frame expected"), NumJudged, Stretch.NumServerFrames, Stretch.NumOwnInputs));
}

void FNetPhysCadenceSessionSpec::RunBufferDriver(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	/** No pawn: a pawn's component sizes its owner's buffer itself on every frame, and here the case is the one driver. */
	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Check(TEXT("Setup.Engaged"), TickUntilEngaged(Fixture), TEXT("Cadence runs in the server world and in every client world within 300 engine frames")))
	{
		return;
	}
	Fixture.TickFrames(90);
	APlayerController* ServerController = Fixture.GetServerPlayerController(OwnerClient);
	if (!Check(TEXT("CAD-07b.Script"), ServerController != nullptr, TEXT("the server has a player controller for the owner")))
	{
		return;
	}
	CA_ASSUME(ServerController != nullptr);

	/** For four seconds something on the server sizes the owner's buffer on every frame, as a pawn's component with dynamic buffer scaling does: four steps more than the buffer had. */
	const float BufferBeforeMs = ServerController->GetTickOffsetBufferTime();
	const int32 LeadBefore = Fixture.GetUpcomingServerFrame(OwnerWorld) - Fixture.GetUpcomingServerFrame(ServerWorld);
	const float DriverBufferMs = BufferBeforeMs + 4000.0f * Fixture.GetStepSeconds();
	const int32 NumDrivenFrames = 120;
	int32 NumFramesWithDriverBuffer = 0;
	for (int32 Index = 0; Index < NumDrivenFrames; ++Index)
	{
		{
			FNetPhysScopedGWorld ServerScope(Fixture.GetServerWorld());
			ServerController->SetTickOffsetBufferTime(DriverBufferMs);
		}
		Fixture.TickFrames(1);
		NumFramesWithDriverBuffer += FMath::IsNearlyEqual(ServerController->GetTickOffsetBufferTime(), DriverBufferMs, 0.01f) ? 1 : 0;
	}
	const int32 LeadDriven = Fixture.GetUpcomingServerFrame(OwnerWorld) - Fixture.GetUpcomingServerFrame(ServerWorld);
	/** Two thirds of the second in which a system that sizes the buffer itself stands down, and then well past it. */
	Fixture.TickFrames(20);
	const bool bDriverInsideGrace = ServerController->HasNetworkPhysicsTickOffsetBufferDriver(1.0);
	const float BufferInsideGraceMs = ServerController->GetTickOffsetBufferTime();
	Fixture.TickFrames(100);
	const bool bDriverAfterGrace = ServerController->HasNetworkPhysicsTickOffsetBufferDriver(1.0);
	const float BufferAfterGraceMs = ServerController->GetTickOffsetBufferTime();
	const int32 LeadAfterGrace = Fixture.GetUpcomingServerFrame(OwnerWorld) - Fixture.GetUpcomingServerFrame(ServerWorld);
	LogValue(TEXT("BufferBeforeMs"), BufferBeforeMs);
	LogValue(TEXT("DriverBufferMs"), DriverBufferMs);
	LogValue(TEXT("FramesWithDriverBuffer"), NumFramesWithDriverBuffer);
	LogValue(TEXT("BufferInsideGraceMs"), BufferInsideGraceMs);
	LogValue(TEXT("BufferAfterGraceMs"), BufferAfterGraceMs);
	LogValue(TEXT("LeadBefore"), LeadBefore);
	LogValue(TEXT("LeadDriven"), LeadDriven);
	LogValue(TEXT("LeadAfterGrace"), LeadAfterGrace);

	Check(TEXT("CAD-07b.1"), NumFramesWithDriverBuffer == NumDrivenFrames && bDriverInsideGrace && FMath::IsNearlyEqual(BufferInsideGraceMs, DriverBufferMs, 0.01f),
		FString::Printf(TEXT("while the driver sized it the owner's buffer was the driver's %.2f ms after %d of %d frames, and %.2f ms twenty frames after its last write; the driver's on every frame and inside the grace period expected: Cadence writes none of its own"), DriverBufferMs, NumFramesWithDriverBuffer, NumDrivenFrames, BufferInsideGraceMs));
	Check(TEXT("CAD-07b.2"), LeadDriven - LeadBefore == 4,
		FString::Printf(TEXT("the owner led the server by %d frames before the driver and by %d after four seconds of a buffer four steps longer; four frames more expected: the offset the client is given follows the driver's buffer"), LeadBefore, LeadDriven));
	Check(TEXT("CAD-07b.3"), !bDriverAfterGrace && LeadAfterGrace == LeadBefore,
		FString::Printf(TEXT("four seconds after the driver's last write the controller counts a driver within the last second (%d), its buffer is %.2f ms and the owner leads by %d frames; no driver and the lead of %d frames it had before the driver expected: Cadence sizes the buffer itself again one second after the last write"), bDriverAfterGrace ? 1 : 0, BufferAfterGraceMs, LeadAfterGrace, LeadBefore));

	RecorderHash.Add(NumFramesWithDriverBuffer);
	RecorderHash.Add(LeadBefore);
	RecorderHash.Add(LeadDriven);
	RecorderHash.Add(LeadAfterGrace);
	RecorderHash.Add(static_cast<double>(BufferAfterGraceMs));
}

void FNetPhysCadenceSessionSpec::RunOffAndOn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), FNetPhysPawnParams());
	if (!Pawn.IsValid())
	{
		return;
	}
	const bool bOwnsOffset = Fixture.GetDriverCapabilities().bOwnsTickOffset;
	const FStretch Before = RunStretch(Pawn, 90, NumJudged);
	LogStretch(TEXT("Before"), Before);
	if (!Check(TEXT("CAD-16a.Script"), Before.NumOwnInputs == NumJudged && Before.MaxErrorCm <= MaxPawnErrorCm, FString::Printf(TEXT("with Cadence running the server applied the owner's input on %d of %d frames and the owner's pawn is at most %.2f cm from the server's"), Before.NumOwnInputs, NumJudged, Before.MaxErrorCm)))
	{
		return;
	}

	ExpectEnableMismatch(*this);
	Fixture.GetSettings().SetInt(TEXT("cadence.Enable"), 0);
	const FStretch Off = RunStretch(Pawn, 240, NumJudged);
	LogStretch(TEXT("Off"), Off);
	bool bFixedStepEverywhere = true;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		bFixedStepEverywhere &= FNetPhysFixture::UsesFixedStep(Fixture.GetWorld(WorldIndex)) && FNetPhysFixture::HasRewindCallback(Fixture.GetWorld(WorldIndex));
	}
	Check(TEXT("CAD-16a.1"), IsEngagedNowhere() && CountExternallyDrivenClients() == 0 && bFixedStepEverywhere,
		FString::Printf(TEXT("eight seconds after it was turned off Cadence runs in no world (%d), no client's tick offset is owned by an external system (%d clients are) and every solver steps a fixed step with its rewind callback (%d)"), IsEngagedNowhere() ? 1 : 0, CountExternallyDrivenClients(), bFixedStepEverywhere ? 1 : 0));
	Check(TEXT("CAD-16a.2"), Off.NumServerFrames == NumJudged && Off.NumOwnInputs == NumJudged && Off.NumFramesCompared == NumJudged && Off.MaxErrorCm <= MaxPawnErrorCm,
		FString::Printf(TEXT("with Cadence off the server applied the owner's own input on %d of the last %d frames and the owner's pawn is at most %.2f cm from the server's over them; every frame and at most %.0f cm expected (the offset changed %d times on the way)"),
			Off.NumOwnInputs, NumJudged, Off.MaxErrorCm, MaxPawnErrorCm, Off.NumOffsetChanges));

	Fixture.GetSettings().SetInt(TEXT("cadence.Enable"), 1);
	const bool bEngagedAgain = TickUntilEngaged(Fixture);
	const FStretch On = RunStretch(Pawn, 240, NumJudged);
	LogStretch(TEXT("OnAgain"), On);
	const int32 ExpectedDriven = bOwnsOffset ? Fixture.NumClients() : 0;
	Check(TEXT("CAD-16a.3"), bEngagedAgain && CountExternallyDrivenClients() == ExpectedDriven,
		FString::Printf(TEXT("turned on again Cadence runs in every world (%d) and %d clients have a tick offset an external system owns; %d expected"), bEngagedAgain ? 1 : 0, CountExternallyDrivenClients(), ExpectedDriven));
	Check(TEXT("CAD-16a.4"), On.NumServerFrames == NumJudged && On.NumOwnInputs == NumJudged && On.NumFramesCompared == NumJudged && On.MaxErrorCm <= MaxPawnErrorCm,
		FString::Printf(TEXT("with Cadence on again the server applied the owner's own input on %d of the last %d frames and the owner's pawn is at most %.2f cm from the server's over them; every frame and at most %.0f cm expected (the offset changed %d times on the way)"),
			On.NumOwnInputs, NumJudged, On.MaxErrorCm, MaxPawnErrorCm, On.NumOffsetChanges));
}

void FNetPhysCadenceSessionSpec::RunVeto(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), FNetPhysPawnParams());
	if (!Pawn.IsValid())
	{
		return;
	}
	if (!Check(TEXT("CAD-16b.Script"), !UCadenceSubsystem::OnQueryEngagementVeto().IsBound(), TEXT("nothing else in the process has bound Cadence's engagement veto")))
	{
		return;
	}
	const FStretch Before = RunStretch(Pawn, 90, NumJudged);
	LogStretch(TEXT("Before"), Before);

	/** A game subsystem's veto: asked of the server world again, it answers that Cadence stays off there for the rest of the world's life. */
	const TWeakObjectPtr<const UWorld> VetoedWorld(Fixture.GetServerWorld());
	UCadenceSubsystem::OnQueryEngagementVeto().BindLambda([VetoedWorld](const UWorld* World, FString& OutReason)
	{
		if (World != nullptr && World == VetoedWorld.Get())
		{
			OutReason = TEXT("vetoed by the case");
			return true;
		}
		return false;
	});
	UCadenceSubsystem::RequestEngagementReevaluation(Fixture.GetServerWorld());
	const FStretch Vetoed = RunStretch(Pawn, 240, NumJudged);
	UCadenceSubsystem::OnQueryEngagementVeto().Unbind();
	LogStretch(TEXT("Vetoed"), Vetoed);

	const UCadenceSubsystem* ServerCadence = Fixture.GetServerWorld() ? Fixture.GetServerWorld()->GetSubsystem<UCadenceSubsystem>() : nullptr;
	Check(TEXT("CAD-16b.1"), ServerCadence != nullptr && ServerCadence->IsEngagementVetoed() && IsEngagedNowhere() && CountExternallyDrivenClients() == 0,
		FString::Printf(TEXT("eight seconds after the veto the server world is vetoed (%d), Cadence runs in no world (%d) and %d clients still have a tick offset an external system owns; vetoed, stopped everywhere and none expected"),
			(ServerCadence != nullptr && ServerCadence->IsEngagementVetoed()) ? 1 : 0, IsEngagedNowhere() ? 1 : 0, CountExternallyDrivenClients()));
	Check(TEXT("CAD-16b.2"), Vetoed.NumServerFrames == NumJudged && Vetoed.NumOwnInputs == NumJudged && Vetoed.NumFramesCompared == NumJudged && Vetoed.MaxErrorCm <= MaxPawnErrorCm,
		FString::Printf(TEXT("after the veto the server applied the owner's own input on %d of the last %d frames and the owner's pawn is at most %.2f cm from the server's over them; every frame and at most %.0f cm expected (the offset changed %d times on the way)"),
			Vetoed.NumOwnInputs, NumJudged, Vetoed.MaxErrorCm, MaxPawnErrorCm, Vetoed.NumOffsetChanges));
}

void FNetPhysCadenceSessionSpec::RunSlowFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), FNetPhysPawnParams());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	TickWithChangingInput(Fixture, Pawn, 90);

	/** The clients do not tick for eleven frames and then tick once with twelve frames of time. */
	const int32 HitchFrames = 12;
	const float StepSeconds = Fixture.GetStepSeconds();
	const int32 FirstHitchStep = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 OwnerLocalBefore = FNetPhysFixture::GetSolverFrame(Fixture.GetWorld(OwnerWorld));
	SetClientTicking(0, StepSeconds);
	TickWithChangingInput(Fixture, Pawn, HitchFrames - 1);
	SetClientTicking(1, StepSeconds * static_cast<float>(HitchFrames));
	TickWithChangingInput(Fixture, Pawn, 1);
	const int32 NumStepsInSlowFrame = FNetPhysFixture::GetSolverFrame(Fixture.GetWorld(OwnerWorld)) - OwnerLocalBefore;
	SetClientTicking(1, StepSeconds);
	TickWithChangingInput(Fixture, Pawn, 1);
	const int32 NumStepsAfterTwoFrames = FNetPhysFixture::GetSolverFrame(Fixture.GetWorld(OwnerWorld)) - OwnerLocalBefore;
	LogValue(TEXT("StepsInSlowFrame"), NumStepsInSlowFrame);
	LogValue(TEXT("StepsAfterTwoFrames"), NumStepsAfterTwoFrames);

	/** Fixed Tick drops no step: the slow frame runs as many sub-ticks as its cap lets it and the frame after it the rest. */
	Check(TEXT("CAD-17.1"), NumStepsInSlowFrame >= 8 && NumStepsAfterTwoFrames == HitchFrames + 1,
		FString::Printf(TEXT("the slow frame ran %d steps and the owner had run %d steps one frame later; at least 8 at once and all %d of the thirteen frames' time expected"), NumStepsInSlowFrame, NumStepsAfterTwoFrames, HitchFrames + 1));

	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	int32 NumStepsWithOneBuild = 0;
	for (int32 Step = OwnerLocalBefore; Step < OwnerLocalBefore + NumStepsAfterTwoFrames; ++Step)
	{
		int32 NumBuilds = 0;
		for (int32 RowIndex = 0; RowIndex < OwnerRows.Num(); ++RowIndex)
		{
			NumBuilds += (OwnerRows[RowIndex].Kind == ENetPhysPawnCallback::BuildInput && !OwnerRows[RowIndex].bIsResim && OwnerRows[RowIndex].LocalFrame == Step) ? 1 : 0;
		}
		NumStepsWithOneBuild += NumBuilds == 1 ? 1 : 0;
	}
	Check(TEXT("CAD-17.2"), NumStepsWithOneBuild == NumStepsAfterTwoFrames, FString::Printf(TEXT("%d of the %d steps of the slow frame and the frame after it built one input of the pawn; every step expected"), NumStepsWithOneBuild, NumStepsAfterTwoFrames));

	/** The owner is back where it was against the server, so its inputs are in time again from a few frames on. */
	const FStretch After = RunStretch(Pawn, 60, NumJudged);
	LogStretch(TEXT("After"), After);
	Check(TEXT("CAD-17.3"), After.NumServerFrames == NumJudged && After.NumOwnInputs == NumJudged,
		FString::Printf(TEXT("from one second after the slow frame the server applied the owner's own input on %d of %d frames; every frame expected: its buffer does not run dry"), After.NumOwnInputs, NumJudged));

	RecorderHash.Add(NumStepsInSlowFrame);
	RecorderHash.Add(NumStepsAfterTwoFrames);
	RecorderHash.Add(NumStepsWithOneBuild);
	RecorderHash.Add(Fixture.GetUpcomingServerFrame(OwnerWorld) - FirstHitchStep);
}

void FNetPhysCadenceSessionSpec::RunOtherStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	/** The reference: the kit's own driver with a 60 Hz async step. */
	FNetPhysCaseContext ReferenceContext = Context;
	ReferenceContext.Driver = GetStockDriverName();
	FNetPhysFixtureOptions ReferenceOptions = MakeFixtureOptions(ReferenceContext);
	ReferenceOptions.PhysicsSettings.AsyncFixedTimeStepSize = 1.0f / 60.0f;
	ReferenceOptions.PhysicsSettings.MaxPhysicsDeltaTime = 1.0f / 30.0f;
	const FNetPhysBodyId ReferencePawn = SetUpPawn(*this, ReferenceOptions, FNetPhysPawnParams());
	if (!ReferencePawn.IsValid())
	{
		return;
	}
	TickWithChangingInput(Fixture, ReferencePawn, 60);
	const FNetPhysPawnFlowStatus ReferenceFlow = Fixture.GetHost().GetPawnFlowStatus(ReferencePawn, OwnerWorld);
	const FNetPhysPawnFlowStatus ReferenceServerFlow = Fixture.GetHost().GetPawnFlowStatus(ReferencePawn, ServerWorld);
	Fixture.TearDown();

	/** Under Fixed Tick the async step stays at 30 Hz and Cadence's own step is 60 Hz. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("cadence.FixedDeltaTime"), FString::Printf(TEXT("%.9g"), 1.0f / 60.0f) });
	const FNetPhysBodyId Pawn = SetUpPawn(*this, Options, FNetPhysPawnParams());
	if (!Pawn.IsValid())
	{
		return;
	}
	TickWithChangingInput(Fixture, Pawn, 60);
	const FNetPhysPawnFlowStatus Flow = Fixture.GetHost().GetPawnFlowStatus(Pawn, OwnerWorld);
	const FNetPhysPawnFlowStatus ServerFlow = Fixture.GetHost().GetPawnFlowStatus(Pawn, ServerWorld);
	FNetPhysStateRow Row;
	const int32 LatestFrame = Fixture.GetRecorder().GetLatestServerFrame(OwnerWorld, Pawn.Index);
	const bool bHasRow = Fixture.GetRecorder().FindState(OwnerWorld, Pawn.Index, LatestFrame, ENetPhysPass::Last, Row);
	LogValue(TEXT("StepSeconds"), Row.StepSeconds);
	LogValue(TEXT("OwnerInputHistory"), Flow.InputHistorySize);
	LogValue(TEXT("OwnerStateHistory"), Flow.StateHistorySize);
	LogValue(TEXT("OwnerInputsPerMessage"), Flow.InputsToNetworkOwner);
	LogValue(TEXT("ServerInputHistory"), ServerFlow.InputHistorySize);
	LogValue(TEXT("ReferenceOwnerInputHistory"), ReferenceFlow.InputHistorySize);
	LogValue(TEXT("ReferenceOwnerStateHistory"), ReferenceFlow.StateHistorySize);
	LogValue(TEXT("ReferenceOwnerInputsPerMessage"), ReferenceFlow.InputsToNetworkOwner);
	LogValue(TEXT("ReferenceServerInputHistory"), ReferenceServerFlow.InputHistorySize);
	Check(TEXT("CAD-30a.1"), bHasRow && FMath::IsNearlyEqual(Row.StepSeconds, 1.0f / 60.0f, 1.e-6f), FString::Printf(TEXT("the owner's solver steps %.6f s; Cadence's 1/60 s expected"), Row.StepSeconds));
	Check(TEXT("CAD-30a.2"), Flow.InputHistorySize == ReferenceFlow.InputHistorySize && Flow.StateHistorySize == ReferenceFlow.StateHistorySize && ServerFlow.InputHistorySize == ReferenceServerFlow.InputHistorySize,
		FString::Printf(TEXT("the pawn's histories hold %d inputs and %d states on the owner and %d inputs on the server; %d, %d and %d expected, as with a 60 Hz async step"),
			Flow.InputHistorySize, Flow.StateHistorySize, ServerFlow.InputHistorySize, ReferenceFlow.InputHistorySize, ReferenceFlow.StateHistorySize, ReferenceServerFlow.InputHistorySize));
	Check(TEXT("CAD-30a.3"), Flow.InputsToNetworkOwner == ReferenceFlow.InputsToNetworkOwner,
		FString::Printf(TEXT("the owner sends %d inputs per message; %d expected, as with a 60 Hz async step"), Flow.InputsToNetworkOwner, ReferenceFlow.InputsToNetworkOwner));

	RecorderHash.Add(Flow.InputHistorySize);
	RecorderHash.Add(Flow.StateHistorySize);
	RecorderHash.Add(Flow.InputsToNetworkOwner);
	RecorderHash.Add(ServerFlow.InputHistorySize);
}

void FNetPhysCadenceSessionSpec::RunStepChange(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), FNetPhysPawnParams());
	if (!Pawn.IsValid())
	{
		return;
	}
	TickWithChangingInput(Fixture, Pawn, 60);
	const int32 ChangeFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const float NewStepSeconds = 1.0f / 60.0f;
	Fixture.GetSettings().SetFloat(TEXT("cadence.FixedDeltaTime"), NewStepSeconds);
	TickWithChangingInput(Fixture, Pawn, 90);

	/** The first server frame each world stepped with the new step. */
	int32 FirstFrames[3] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds() && WorldIndex < 3; ++WorldIndex)
	{
		const int32 LatestFrame = Fixture.GetRecorder().GetLatestServerFrame(WorldIndex, Pawn.Index);
		for (int32 Frame = ChangeFrame - 10; Frame <= LatestFrame && FirstFrames[WorldIndex] == INDEX_NONE; ++Frame)
		{
			FNetPhysStateRow Row;
			if (Fixture.GetRecorder().FindState(WorldIndex, Pawn.Index, Frame, ENetPhysPass::First, Row) && FMath::IsNearlyEqual(Row.StepSeconds, NewStepSeconds, 1.e-6f))
			{
				FirstFrames[WorldIndex] = Frame;
			}
		}
	}
	LogValue(TEXT("ServerFirstFrameFromChange"), FirstFrames[ServerWorld] - ChangeFrame);
	LogValue(TEXT("OwnerFirstFrameFromChange"), FirstFrames[OwnerWorld] - ChangeFrame);
	LogValue(TEXT("ObserverFirstFrameFromChange"), FirstFrames[ObserverWorld] - ChangeFrame);
	Check(TEXT("CAD-30b.1"), FirstFrames[ServerWorld] != INDEX_NONE && FirstFrames[OwnerWorld] == FirstFrames[ServerWorld] && FirstFrames[ObserverWorld] == FirstFrames[ServerWorld],
		FString::Printf(TEXT("the first frame stepped with the new step is %+d on the server, %+d on the owner and %+d on the observer, counted from the change; the same server frame everywhere expected"),
			FirstFrames[ServerWorld] - ChangeFrame, FirstFrames[OwnerWorld] - ChangeFrame, FirstFrames[ObserverWorld] - ChangeFrame));

	const FStretch After = RunStretch(Pawn, 120, NumJudged);
	LogStretch(TEXT("After"), After);
	Check(TEXT("CAD-30b.2"), After.NumServerFrames == NumJudged && After.NumOwnInputs == NumJudged && After.MaxErrorCm <= MaxPawnErrorCm,
		FString::Printf(TEXT("at the new step the server applied the owner's own input on %d of the last %d frames and the owner's pawn is at most %.2f cm from the server's; every frame and at most %.0f cm expected"), After.NumOwnInputs, NumJudged, After.MaxErrorCm, MaxPawnErrorCm));

	RecorderHash.Add(FirstFrames[ServerWorld] - ChangeFrame);
	RecorderHash.Add(FirstFrames[OwnerWorld] - ChangeFrame);
	RecorderHash.Add(FirstFrames[ObserverWorld] - ChangeFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
