// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestDriver.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Robust, the threaded rows: what still holds with every physics step on a worker thread, and whether a run repeats. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustThreadedSpec, "Robust", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What one run of the pawn script measured. */
	struct FPawnScriptResult
	{
		bool bRan = false;
		uint64 Hash = 0;
		int32 NumHashedRows = 0;
		int32 NumOwnerResims = 0;
		int32 NumObserverResims = 0;
		double ServerTravelCm = 0.0;
		double OwnerErrorCm = 0.0;
		double ObserverErrorCm = 0.0;
		int32 NumFramesCompared = 0;
		FNetPhysInputComparison Inputs;
		int32 NumInputFrames = 0;
	};

	/** A pawn holds a direction for 90 frames, is moved 50 cm aside on its owner halfway, and rests for 120 frames. */
	FPawnScriptResult RunPawnScript(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunForcedDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunPawnInvariants(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** Runs the pawn script NumRuns times, each on a fixture of its own, and checks under IdPrefix that every run gave the same recorder rows. */
	void RunPawnScriptRepeated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, int32 NumRuns, bool bFeedsRecorderHash);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	/** The pawn is in Resimulation and at rest when it is judged. */
	static constexpr double ConvergedCm = UE::NetPhysics::Tests::RestRule::RestCm;
	static constexpr int32 NumConvergedFrames = 10;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustThreadedSpec)

void FNetPhysRobustThreadedSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	const FName ThreadedDriver[] = { GetStockThreadedDriverName() };
	ForEachHostAndDriverOf(ThreadedDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ROB-06a A forced divergence is corrected with the physics steps on worker threads"), [this, Context]()
		{
			RunForcedDivergence(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("ROB-06b A pawn's move converges and each input is applied once with the physics steps on worker threads"), [this, Context]()
		{
			RunPawnInvariants(Context);
		}, ENetPhysHostCapability::Pawn);

		/** A step on a worker thread races the game-thread code of its own tick, so a pass of this case means the race did not show in six runs, not that it is gone. */
		Case(TEXT("ROB-08b The pawn script run six times with the physics steps on worker threads gives the same recorder rows"), [this, Context]()
		{
			RunPawnScriptRepeated(Context, TEXT("ROB-08b"), 6, /*bFeedsRecorderHash*/ false);
		}, ENetPhysHostCapability::Pawn);
	});

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ROB-08a The pawn script run twice gives the same recorder rows"), [this, Context]()
		{
			RunPawnScriptRepeated(Context, TEXT("ROB-08a"), 2, /*bFeedsRecorderHash*/ true);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysRobustThreadedSpec::RunForcedDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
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
	Fixture.TickPhysicsFrames(30);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(50.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(90);

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	Check(TEXT("ROB-06a.1"), NumOwnerResims >= 1, FString::Printf(TEXT("the owner resimulated %d times for a body moved 50 cm on it (at least once expected)"), NumOwnerResims));

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumOwnerFrames = 0;
	const double OwnerErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - NumConvergedFrames + 1, LatestServerFrame, ENetPhysPass::Last, NumOwnerFrames);
	int32 NumObserverFrames = 0;
	const double ObserverErrorCm = Recorder.MeasureMaxPositionError(ObserverWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - NumConvergedFrames + 1, LatestServerFrame, ENetPhysPass::Last, NumObserverFrames);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	Check(TEXT("ROB-06a.2"), NumOwnerFrames > 0 && OwnerErrorCm <= ConvergedCm, FString::Printf(TEXT("over the last %d server frames the owner is at most %.3f cm from the server (%d frames compared; bound %.1f cm)"), NumConvergedFrames, OwnerErrorCm, NumOwnerFrames, ConvergedCm));
	Check(TEXT("ROB-06a.3"), NumObserverFrames > 0 && ObserverErrorCm <= ConvergedCm, FString::Printf(TEXT("over the last %d server frames the observer is at most %.3f cm from the server (%d frames compared; bound %.1f cm)"), NumConvergedFrames, ObserverErrorCm, NumObserverFrames, ConvergedCm));
}

FNetPhysRobustThreadedSpec::FPawnScriptResult FNetPhysRobustThreadedSpec::RunPawnScript(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FPawnScriptResult Result;
	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return Result;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return Result;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return Result;
	}
	Fixture.TickPhysicsFrames(30);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	FNetPhysStateRow StartRow;
	Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, ScriptStartFrame - 1, ENetPhysPass::Last, StartRow);

	Host.SetPawnMoveInput(Pawn, FVector2D(0.6, 0.0));
	Fixture.TickFrames(45);
	Fixture.DisplaceOnClient(Pawn, OwnerClient, FVector(0.0, 50.0, 0.0));
	Fixture.TickFrames(45);
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Fixture.TickFrames(120);

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index);
	FNetPhysStateRow EndRow;
	Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, LatestServerFrame, ENetPhysPass::Last, EndRow);
	Result.ServerTravelCm = EndRow.Position.X - StartRow.Position.X;
	Result.NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	Result.NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;

	int32 NumOwnerFrames = 0;
	Result.OwnerErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Pawn.Index, LatestServerFrame - NumConvergedFrames + 1, LatestServerFrame, ENetPhysPass::Last, NumOwnerFrames);
	int32 NumObserverFrames = 0;
	Result.ObserverErrorCm = Recorder.MeasureMaxPositionError(ObserverWorld, FNetPhysFixture::ServerWorldIndex, Pawn.Index, LatestServerFrame - NumConvergedFrames + 1, LatestServerFrame, ENetPhysPass::Last, NumObserverFrames);
	Result.NumFramesCompared = FMath::Min(NumOwnerFrames, NumObserverFrames);

	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::ServerWorldIndex);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	Result.NumInputFrames = LatestServerFrame - ScriptStartFrame + 1;
	Result.Inputs = CompareAppliedInputs(ServerRows, OwnerRows, ScriptStartFrame, LatestServerFrame);

	FNetPhysRecorderHash Hash;
	Recorder.AddRowsToHash(Hash, ScriptStartFrame);
	Hash.Add(Result.Inputs.NumServerFrames);
	Hash.Add(Result.Inputs.NumEqual);
	Result.Hash = Hash.GetValue();
	Result.NumHashedRows = Hash.GetNumRows();
	Result.bRan = true;
	UE_LOGF(LogNetPhysicsTests, Display, "PawnScript Path=%ls Hash=%016llx Rows=%d OwnerResims=%d ObserverResims=%d ServerTravelCm=%.3f OwnerErrorCm=%.3f ObserverErrorCm=%.3f InputFrames=%d InputsApplied=%d InputsEqual=%d InputsDifferent=%d",
		*GetTestFullName(), Result.Hash, Result.NumHashedRows, Result.NumOwnerResims, Result.NumObserverResims, Result.ServerTravelCm, Result.OwnerErrorCm, Result.ObserverErrorCm, Result.NumInputFrames, Result.Inputs.NumServerFrames, Result.Inputs.NumEqual, Result.Inputs.NumDifferent);
	return Result;
}

void FNetPhysRobustThreadedSpec::RunPawnInvariants(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	const FPawnScriptResult Result = RunPawnScript(Context);
	if (!Result.bRan)
	{
		return;
	}
	if (!Check(TEXT("ROB-06b.Script"), Result.ServerTravelCm > 100.0, FString::Printf(TEXT("on the server the pawn travelled %.1f cm along its input (more than 100 cm expected)"), Result.ServerTravelCm)))
	{
		return;
	}
	Check(TEXT("ROB-06b.1"), Result.Inputs.NumServerFrames == Result.NumInputFrames && Result.Inputs.NumEqual == Result.NumInputFrames,
		FString::Printf(TEXT("over the %d server frames of the script the server applied an input on %d and %d of them are the input the owner built for that frame (%d another value, first at frame %d; %d the owner built nothing for)"),
			Result.NumInputFrames, Result.Inputs.NumServerFrames, Result.Inputs.NumEqual, Result.Inputs.NumDifferent, Result.Inputs.FirstDifferentServerFrame, Result.Inputs.NumWithoutOwnerInput));
	Check(TEXT("ROB-06b.2"), Result.NumOwnerResims >= 1, FString::Printf(TEXT("the owner resimulated %d times for a pawn moved 50 cm aside on it (at least once expected); the observer %d times"), Result.NumOwnerResims, Result.NumObserverResims));
	Check(TEXT("ROB-06b.3"), Result.NumFramesCompared > 0 && Result.OwnerErrorCm <= ConvergedCm && Result.ObserverErrorCm <= ConvergedCm,
		FString::Printf(TEXT("over the last %d server frames the owner is at most %.3f cm and the observer at most %.3f cm from the server (%d frames compared; bound %.1f cm)"), NumConvergedFrames, Result.OwnerErrorCm, Result.ObserverErrorCm, Result.NumFramesCompared, ConvergedCm));
}

void FNetPhysRobustThreadedSpec::RunPawnScriptRepeated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, int32 NumRuns, bool bFeedsRecorderHash)
{
	using namespace UE::NetPhysics::Tests;

	FPawnScriptResult First;
	int32 NumRan = 0;
	int32 NumDifferent = 0;
	FString Hashes;
	for (int32 RunIndex = 0; RunIndex < NumRuns; ++RunIndex)
	{
		const FPawnScriptResult Result = RunPawnScript(Context);
		Fixture.TearDown();
		if (!Result.bRan)
		{
			break;
		}
		++NumRan;
		if (RunIndex == 0)
		{
			First = Result;
		}
		else if (Result.Hash != First.Hash || Result.NumHashedRows != First.NumHashedRows)
		{
			++NumDifferent;
		}
		Hashes += FString::Printf(TEXT("%s%016llx (%d rows, %d and %d resims)"), RunIndex == 0 ? TEXT("") : TEXT(", "), Result.Hash, Result.NumHashedRows, Result.NumOwnerResims, Result.NumObserverResims);
	}
	LogValue(TEXT("RunsDifferentFromFirst"), NumDifferent);
	if (!Check(*FString::Printf(TEXT("%s.Script"), IdPrefix), NumRan == NumRuns && First.ServerTravelCm > 100.0, FString::Printf(TEXT("the script ran %d of %d times and the server moved the pawn %.1f cm in the first run (more than 100 cm expected)"), NumRan, NumRuns, First.ServerTravelCm)))
	{
		return;
	}
	Check(*FString::Printf(TEXT("%s.1"), IdPrefix), First.NumHashedRows > 0 && NumDifferent == 0,
		FString::Printf(TEXT("%d of the %d runs after the first gave other recorder rows than the first (none expected); hash, rows, owner and observer resims per run: %s"), NumDifferent, NumRuns - 1, *Hashes));
	if (bFeedsRecorderHash)
	{
		RecorderHash.Add(First.NumHashedRows);
		RecorderHash.Add(static_cast<double>(First.Hash >> 11));
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
