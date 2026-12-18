// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Math/IntPoint.h"
#include "Misc/AutomationTest.h"
#include "NetPhysCadenceDriver.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::TickParity
{
	/** What one run of a script left in the recorder, with frames counted from the script's start. */
	struct FParityRun
	{
		struct FRow
		{
			int32 WorldIndex = 0;
			int32 BodyIndex = 0;
			int32 Frame = 0;
			bool bFirstPass = false;
			FNetPhysStateRow State;
		};

		TArray<FRow> Rows;
		/** Per world: the resimulations as start frame and steps. */
		TArray<FIntPoint> Resims;
		TArray<int32> NumResimsPerWorld;
		FNetPhysRecorderHash Hash;
		bool bRan = false;
	};
}

/** Kit.TickParity: the kit's own tick and the Cadence test fixture's tick with Cadence idle give the same recorder rows for one script, so a difference under a Cadence driver is Cadence's and not the tick's. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceTickParitySpec, "Kit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Three bodies with scripted forces and one divergence forced on the owner. */
	UE::NetPhysics::Tests::Private::TickParity::FParityRun RunBodiesScript(FName Driver);
	/** A pawn the owner drives with an input that changes on every frame. */
	UE::NetPhysics::Tests::Private::TickParity::FParityRun RunPawnScript(FName Driver);
	/** Reads every row of every world over the script's frames, and the resimulations, relative to BaseServerFrame. */
	void CollectRun(int32 BaseServerFrame, int32 NumFrames, UE::NetPhysics::Tests::Private::TickParity::FParityRun& OutRun);
	/** Checks that two runs hold the same rows and resimulations, naming the first that differs. */
	void CheckSameRows(const TCHAR* Id, const UE::NetPhysics::Tests::Private::TickParity::FParityRun& Kit, const UE::NetPhysics::Tests::Private::TickParity::FParityRun& CadenceOff);

	static constexpr int32 OwnerClient = 0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceTickParitySpec)

void FNetPhysCadenceTickParitySpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::TickParity;

	Describe(TEXT("TickParity"), [this]()
	{
		AfterEach([this]()
		{
			Fixture.TearDown();
		});

		Case(TEXT("KIT-TP01 Bodies and one forced divergence"), [this]()
		{
			const FParityRun Kit = RunBodiesScript(GetStockDriverName());
			Fixture.TearDown();
			const FParityRun CadenceOff = RunBodiesScript(GetCadenceOffDriverName());
			CheckSameRows(TEXT("KIT-TP01.1"), Kit, CadenceOff);
		});

		Case(TEXT("KIT-TP02 A pawn with changing input"), [this]()
		{
			const FParityRun Kit = RunPawnScript(GetStockDriverName());
			Fixture.TearDown();
			const FParityRun CadenceOff = RunPawnScript(GetCadenceOffDriverName());
			CheckSameRows(TEXT("KIT-TP02.1"), Kit, CadenceOff);
		});
	});
}

void FNetPhysCadenceTickParitySpec::CollectRun(int32 BaseServerFrame, int32 NumFrames, UE::NetPhysics::Tests::Private::TickParity::FParityRun& OutRun)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::TickParity;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumBodies = Fixture.GetHost().NumBodies();
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		for (int32 BodyIndex = 0; BodyIndex < NumBodies; ++BodyIndex)
		{
			for (int32 Frame = 0; Frame < NumFrames; ++Frame)
			{
				for (int32 PassIndex = 0; PassIndex < 2; ++PassIndex)
				{
					FParityRun::FRow Row;
					Row.WorldIndex = WorldIndex;
					Row.BodyIndex = BodyIndex;
					Row.Frame = Frame;
					Row.bFirstPass = PassIndex == 0;
					if (Recorder.FindState(WorldIndex, BodyIndex, BaseServerFrame + Frame, Row.bFirstPass ? ENetPhysPass::First : ENetPhysPass::Last, Row.State))
					{
						OutRun.Rows.Add(Row);
					}
				}
			}
		}
		const int32 NumResims = Recorder.NumResims(WorldIndex);
		OutRun.NumResimsPerWorld.Add(NumResims);
		for (int32 ResimIndex = 0; ResimIndex < NumResims; ++ResimIndex)
		{
			const FNetPhysResimRow Resim = Recorder.GetResim(WorldIndex, ResimIndex);
			OutRun.Resims.Add(FIntPoint(Resim.StartServerFrame - BaseServerFrame, Resim.NumSteps));
		}
	}
	Recorder.AddRowsToHash(OutRun.Hash, BaseServerFrame);
	OutRun.bRan = true;
}

UE::NetPhysics::Tests::Private::TickParity::FParityRun FNetPhysCadenceTickParitySpec::RunBodiesScript(FName Driver)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::TickParity;

	FParityRun Run;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(FNetPhysCaseContext{ Driver, GetActorHostName() });
	if (!Fixture.SetUp(*this, Options))
	{
		return Run;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	/** A body hung at 300 cm until the script drops it, one at rest that the owner alone moves, and one the script pushes along the floor. */
	FNetPhysBodyParams FallingParams;
	FallingParams.Location = FVector(0.0, 0.0, 300.0 + Host.GetBodyHalfHeight());
	FallingParams.bEnableGravity = false;
	const FNetPhysBodyId FallingBody = Host.SpawnBody(FallingParams);
	FNetPhysBodyParams RestingParams;
	RestingParams.Location = FVector(0.0, 400.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId RestingBody = Host.SpawnBody(RestingParams);
	FNetPhysBodyParams PushedParams;
	PushedParams.Location = FVector(0.0, 800.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId PushedBody = Host.SpawnBody(PushedParams);

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return Run;
	}
	Fixture.TickPhysicsFrames(30);

	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30;
	FNetPhysScriptedForce Drop;
	Drop.BodyIndex = FallingBody.Index;
	Drop.Acceleration = FVector(0.0, 0.0, -980.0);
	Drop.StartServerFrame = ScriptStartFrame;
	Fixture.GetRecorder().AddScriptedForce(Drop);
	FNetPhysScriptedForce Push;
	Push.BodyIndex = PushedBody.Index;
	Push.Acceleration = FVector(1000.0, 0.0, 0.0);
	Push.StartServerFrame = ScriptStartFrame;
	Push.EndServerFrame = ScriptStartFrame + 60;
	Fixture.GetRecorder().AddScriptedForce(Push);

	Fixture.TickPhysicsFrames(75);
	Fixture.DisplaceOnClient(RestingBody, OwnerClient, FVector(50.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(120);

	const int32 NumOwnerResims = Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	Check(TEXT("KIT-TP01.Script"), NumOwnerResims >= 1, FString::Printf(TEXT("under %s the script made the owner resimulate %d times, at least once expected"), *Driver.ToString(), NumOwnerResims));
	CollectRun(ScriptStartFrame, 150, Run);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, ScriptStartFrame);
	return Run;
}

UE::NetPhysics::Tests::Private::TickParity::FParityRun FNetPhysCadenceTickParitySpec::RunPawnScript(FName Driver)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::TickParity;

	FParityRun Run;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(FNetPhysCaseContext{ Driver, GetActorHostName() });
	if (!Fixture.SetUp(*this, Options))
	{
		return Run;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return Run;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return Run;
	}
	Fixture.TickPhysicsFrames(30);

	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumScriptFrames = 150;
	for (int32 Index = 0; Index < NumScriptFrames; ++Index)
	{
		/** A push forward for thirty frames, then back, with a size that changes on every frame. */
		const float Size = 0.25f + 0.125f * static_cast<float>(Index % 5);
		Host.SetPawnMoveInput(Pawn, FVector2D(((Index / 30) % 2) == 0 ? Size : -Size, 0.0));
		Fixture.TickFrames(1);
	}

	FNetPhysStateRow FirstRow;
	FNetPhysStateRow LastRow;
	const bool bMoved = Fixture.GetRecorder().FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, ScriptStartFrame, ENetPhysPass::Last, FirstRow)
		&& Fixture.GetRecorder().FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, ScriptStartFrame + 25, ENetPhysPass::Last, LastRow)
		&& FVector::Dist(FirstRow.Position, LastRow.Position) > 1.0;
	Check(TEXT("KIT-TP02.Script"), bMoved, FString::Printf(TEXT("under %s the owner's input moved the pawn on the server by %.2f cm in 25 frames, more than 1 cm expected"), *Driver.ToString(), FVector::Dist(FirstRow.Position, LastRow.Position)));
	CollectRun(ScriptStartFrame, NumScriptFrames - 20, Run);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, ScriptStartFrame);
	return Run;
}

void FNetPhysCadenceTickParitySpec::CheckSameRows(const TCHAR* Id, const UE::NetPhysics::Tests::Private::TickParity::FParityRun& Kit, const UE::NetPhysics::Tests::Private::TickParity::FParityRun& CadenceOff)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::TickParity;

	if (!Check(Id, Kit.bRan && CadenceOff.bRan, TEXT("the script did not run under both drivers")))
	{
		return;
	}
	LogValue(TEXT("KitRows"), Kit.Rows.Num());
	LogValue(TEXT("CadenceOffRows"), CadenceOff.Rows.Num());
	LogValue(TEXT("KitResims"), Kit.Resims.Num());
	LogValue(TEXT("CadenceOffResims"), CadenceOff.Resims.Num());

	FString FirstDifference;
	int32 NumDifferentRows = 0;
	const int32 NumRows = FMath::Min(Kit.Rows.Num(), CadenceOff.Rows.Num());
	for (int32 RowIndex = 0; RowIndex < NumRows; ++RowIndex)
	{
		const FParityRun::FRow& KitRow = Kit.Rows[RowIndex];
		const FParityRun::FRow& OffRow = CadenceOff.Rows[RowIndex];
		const bool bSameKey = KitRow.WorldIndex == OffRow.WorldIndex && KitRow.BodyIndex == OffRow.BodyIndex && KitRow.Frame == OffRow.Frame && KitRow.bFirstPass == OffRow.bFirstPass;
		const bool bSameState = KitRow.State.Position == OffRow.State.Position && KitRow.State.LinearVelocity == OffRow.State.LinearVelocity && KitRow.State.Pass == OffRow.State.Pass;
		if (bSameKey && bSameState)
		{
			continue;
		}
		++NumDifferentRows;
		if (FirstDifference.IsEmpty())
		{
			FirstDifference = FString::Printf(TEXT("world %d body %d frame %d %s pass: the kit's tick has position %s velocity %s pass %d, the Cadence fixture's tick has world %d body %d frame %d position %s velocity %s pass %d"),
				KitRow.WorldIndex, KitRow.BodyIndex, KitRow.Frame, KitRow.bFirstPass ? TEXT("first") : TEXT("last"), *KitRow.State.Position.ToString(), *KitRow.State.LinearVelocity.ToString(), KitRow.State.Pass,
				OffRow.WorldIndex, OffRow.BodyIndex, OffRow.Frame, *OffRow.State.Position.ToString(), *OffRow.State.LinearVelocity.ToString(), OffRow.State.Pass);
		}
	}
	LogValue(TEXT("DifferentRows"), NumDifferentRows);
	Check(Id, Kit.Rows.Num() == CadenceOff.Rows.Num() && Kit.Rows.Num() > 0 && NumDifferentRows == 0,
		FString::Printf(TEXT("the kit's tick recorded %d rows and the Cadence fixture's tick with Cadence idle %d; %d rows differ; first: %s"), Kit.Rows.Num(), CadenceOff.Rows.Num(), NumDifferentRows, FirstDifference.IsEmpty() ? TEXT("none") : *FirstDifference));
	Check(Id, Kit.Resims == CadenceOff.Resims && Kit.NumResimsPerWorld == CadenceOff.NumResimsPerWorld,
		FString::Printf(TEXT("the kit's tick ran %d resimulations and the Cadence fixture's tick with Cadence idle %d, or they start on other frames or run other numbers of steps"), Kit.Resims.Num(), CadenceOff.Resims.Num()));
	Check(Id, Kit.Hash.GetValue() == CadenceOff.Hash.GetValue() && Kit.Hash.GetNumRows() == CadenceOff.Hash.GetNumRows(),
		FString::Printf(TEXT("the recorder hash of every row since set-up is %016llx over %d values under the kit's tick and %016llx over %d under the Cadence fixture's tick with Cadence idle"),
			Kit.Hash.GetValue(), Kit.Hash.GetNumRows(), CadenceOff.Hash.GetValue(), CadenceOff.Hash.GetNumRows()));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
