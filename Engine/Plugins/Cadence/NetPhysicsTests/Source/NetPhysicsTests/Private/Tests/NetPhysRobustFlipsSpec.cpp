// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysNpcFlow.h"
#include "NetPhysNpcRows.h"
#include "NetPhysRobustScenes.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Robust, console variables flipped during play: one script run without the flip and with it, and what the flip changes pinned per variable. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustFlipsSpec, "Robust", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** A console variable set to Value two seconds into the script and to ValueBack five seconds later. */
	struct FFlip
	{
		const TCHAR* Name = nullptr;
		const TCHAR* Value = nullptr;
		const TCHAR* ValueBack = nullptr;
	};

	/** What the pawn of a flip case is. */
	struct FFlipSetup
	{
		bool bRaiseQuantization = false;
		/** True: the pawn's data types are registered with the network physics snapshot before it spawns. */
		bool bSnapshotType = false;
	};

	/** What one run of the script measured. */
	struct FFlipResult
	{
		bool bRan = false;
		uint64 Hash = 0;
		int32 NumHashedRows = 0;
		/** Server frames between the flip and the flip back, and after the flip back, on which the server applied the owner's own input. */
		int32 NumFramesWhileFlipped = 0;
		int32 NumEqualWhileFlipped = 0;
		int32 NumAlteredWhileFlipped = 0;
		int32 NumFramesAfter = 0;
		int32 NumEqualAfter = 0;
		int32 NumOwnerResims = 0;
		int32 NumObserverResims = 0;
		double ObserverFirstBeliefWhileFlippedCm = 0.0;
		double RestErrorCm = 0.0;
		bool bAllCompared = false;
		/** Both clients still have their tick offset and the pawn at the end. */
		bool bClientsConnected = false;
		bool bInSnapshotWhileFlipped = false;
		bool bInSnapshotAfter = false;
		/** Server rows of the pawn between the flip and the flip back that lie on the grid of two decimals. */
		int32 NumServerRowsWhileFlipped = 0;
		int32 NumServerRowsOnGrid = 0;
	};

	/** What a flip case pins, as the first clean run measured it: whether the flip leaves every recorded row as it is, and the flipped run's counts and end. */
	struct FFlipPins
	{
		bool bSameRows = true;
		/** Of 112 server frames between the flips: those on which the server applied the owner's own input (108 without a flip: four are holes of the lost packets). */
		int32 NumEqualWhileFlipped = 108;
		int32 NumOwnerResims = 1;
		int32 NumObserverResims = 3;
		/** True: the clients end within the convergence bound; false: the farthest client rests RestCm from the server, within a factor of 1.5. */
		bool bConverges = true;
		double RestCm = 0.0;
		/** True: the server's component is in the snapshot between the flips and out of it after. */
		bool bJoinsSnapshot = false;
	};

	FFlipResult RunScript(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FFlipSetup& Setup, TConstArrayView<FFlip> Flips, bool bFlip);
	void RunFlip(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, const FFlipSetup& Setup, TConstArrayView<FFlip> Flips, const FFlipPins& Pins);
	/** Defines the case and, when its pawn does not rest where the server has it, the case "<id>r" that judges the rest too; Body is given the id it runs as. */
	void CaseWithRest(const TCHAR* CaseId, const TCHAR* Title, TFunction<void(const TCHAR*)> Body);
	void LogResult(const TCHAR* Prefix, const FFlipResult& Result);
	static FString MakeId(const TCHAR* CaseId, const TCHAR* Suffix);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustFlipsSpec)

void FNetPhysRobustFlipsSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		CaseWithRest(TEXT("ROB-09a"), TEXT("The unreliable flow turned off during play and on again"), [this, Context](const TCHAR* CaseId)
		{
			const FFlip Flips[] = { { TEXT("np2.Resim.EnableUnreliableFlow"), TEXT("0"), TEXT("1") } };
			/** Characterization: with the flow off the server gets no input and holds what it has (1 of 112 frames the owner's own, 28 owner resimulations); set back, the flow resumes. */
			RunFlip(Context, CaseId, FFlipSetup(), Flips, FFlipPins{ false, 1, 28, 6, true, 0.0, false });
		});

		CaseWithRest(TEXT("ROB-09b"), TEXT("The reliable flow turned on during play and off again"), [this, Context](const TCHAR* CaseId)
		{
			const FFlip Flips[] = { { TEXT("np2.Resim.EnableReliableFlow"), TEXT("1"), TEXT("0") } };
			/** Characterization: with no input flagged important the flip changes no recorded row. */
			RunFlip(Context, CaseId, FFlipSetup(), Flips, FFlipPins());
		});

		CaseWithRest(TEXT("ROB-09c"), TEXT("The compare flags turned on during play and off again"), [this, Context](const TCHAR* CaseId)
		{
			const FFlip Flips[] =
			{
				{ TEXT("np2.Resim.CompareStateToTriggerRewind"), TEXT("1"), TEXT("0") },
				{ TEXT("np2.Resim.CompareStateToTriggerRewind.IncludeSimProxies"), TEXT("1"), TEXT("0") },
				{ TEXT("np2.Resim.CompareInputToTriggerRewind"), TEXT("1"), TEXT("0") },
			};
			/** Characterization: a component reads the compare flags when it is constructed; the flip changes no recorded row. */
			RunFlip(Context, CaseId, FFlipSetup(), Flips, FFlipPins());
		});

		CaseWithRest(TEXT("ROB-09d"), TEXT("Stateful delta serialization turned off during play and on again"), [this, Context](const TCHAR* CaseId)
		{
			const FFlip Flips[] = { { TEXT("np2.Resim.StatefulDeltaSerialization.Enable"), TEXT("0"), TEXT("1") } };
			/** Characterization: a message in flight is read in the other format (the bit reader's overflow ensure), 4 more inputs are altered, the observer resimulates 36 times and a client ends 14.4 cm from the server. */
			UE::NetPhysics::Tests::ActRows::ExpectEnsureReports(*this, { TEXT("FBitReader::SetOverflowed() called!") });
			RunFlip(Context, CaseId, FFlipSetup(), Flips, FFlipPins{ false, 104, 1, 36, false, 14.4, false });
		});

		CaseWithRest(TEXT("ROB-09e"), TEXT("The snapshot turned on during play and off again"), [this, Context](const TCHAR* CaseId)
		{
			const FFlip Flips[] = { { TEXT("np2.Snapshot.Enable"), TEXT("1"), TEXT("0") } };
			FFlipSetup Setup;
			Setup.bSnapshotType = true;
			/** Characterization: the component joins the snapshot on the flip and leaves it on the flip back; the observer resimulates five times instead of three. */
			RunFlip(Context, CaseId, Setup, Flips, FFlipPins{ false, 108, 1, 5, true, 0.0, true });
		});

		CaseWithRest(TEXT("ROB-09f"), TEXT("Per-step quantization turned on during play and off again"), [this, Context](const TCHAR* CaseId)
		{
			const FFlip Flips[] = { { TEXT("np2.Quantization.Enabled"), TEXT("1"), TEXT("0") } };
			FFlipSetup Setup;
			Setup.bRaiseQuantization = true;
			/** Characterization: the quantization object is made with the scene; the flip changes no recorded row and puts no server row on the grid. */
			RunFlip(Context, CaseId, Setup, Flips, FFlipPins());
		});

		CaseWithRest(TEXT("ROB-09g"), TEXT("Validation moved to the game thread during play and back"), [this, Context](const TCHAR* CaseId)
		{
			const FFlip Flips[] = { { TEXT("np2.Resim.ValidateDataOnGameThread"), TEXT("1"), TEXT("0") } };
			/** Characterization: the flip changes no recorded row. */
			RunFlip(Context, CaseId, FFlipSetup(), Flips, FFlipPins());
		});
	});
}

void FNetPhysRobustFlipsSpec::CaseWithRest(const TCHAR* CaseId, const TCHAR* Title, TFunction<void(const TCHAR*)> Body)
{
	using namespace UE::NetPhysics::Tests;

	Case(FString::Printf(TEXT("%s %s"), CaseId, Title), [Body, CaseId]() { Body(CaseId); }, ENetPhysHostCapability::Pawn);
	if (RestRule::HasRestCaseOfItsOwn(CaseId))
	{
		const FString RestId = FString(CaseId) + TEXT("r");
		Case(FString::Printf(TEXT("%s %s, the pawn rests where the server has it"), *RestId, Title), [Body, RestId]() { Body(*RestId); }, ENetPhysHostCapability::Pawn);
	}
}

FString FNetPhysRobustFlipsSpec::MakeId(const TCHAR* CaseId, const TCHAR* Suffix)
{
	return FString::Printf(TEXT("%s.%s"), CaseId, Suffix);
}

FNetPhysRobustFlipsSpec::FFlipResult FNetPhysRobustFlipsSpec::RunScript(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FFlipSetup& Setup, TConstArrayView<FFlip> Flips, bool bFlip)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcFlow;

	FFlipResult Result;
	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return Result;
	}
	IHost& Host = Fixture.GetHost();
	if (Setup.bSnapshotType)
	{
		Host.SetPawnSnapshotTypeRegistered(true, /*bReplicateMovement*/ false);
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.bLogLegacyValidation = true;
	Params.bRaiseQuantization = Setup.bRaiseQuantization;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return Result;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FSampler Sampler(Fixture, Pawn);
	Sampler.Tick(90);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 ResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };

	/** Two seconds in the variables flip. Then six lost owner packets leave holes in the server's inputs, and the pawn is moved 50 cm aside on its owner. */
	const int32 FlipFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	if (bFlip)
	{
		for (int32 FlipIndex = 0; FlipIndex < Flips.Num(); ++FlipIndex)
		{
			Fixture.GetSettings().SetString(Flips[FlipIndex].Name, Flips[FlipIndex].Value);
		}
	}
	Sampler.Tick(30);
	LoseOwnerPackets(Fixture, Sampler, 6, 24);
	Fixture.DisplaceOnClient(Pawn, OwnerClient, FVector(0.0, 50.0, 0.0));
	Sampler.Tick(60);
	Result.bInSnapshotWhileFlipped = Host.GetPawnTransportStatus(Pawn, ServerWorld).bIsInSnapshot;
	const int32 BackFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	if (bFlip)
	{
		for (int32 FlipIndex = 0; FlipIndex < Flips.Num(); ++FlipIndex)
		{
			Fixture.GetSettings().SetString(Flips[FlipIndex].Name, Flips[FlipIndex].ValueBack);
		}
	}
	Sampler.Tick(90);
	const int32 LastFedFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D::ZeroVector);
	Sampler.Tick(90, /*bFeedOwner*/ false);
	Result.bInSnapshotAfter = Host.GetPawnTransportStatus(Pawn, ServerWorld).bIsInSnapshot;

	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const FNetPhysInputComparison WhileFlipped = CompareAppliedInputs(ServerRows, OwnerRows, FlipFrame + 8, BackFrame - 1);
	const FNetPhysInputComparison After = CompareAppliedInputs(ServerRows, OwnerRows, LastFedFrame - 44, LastFedFrame);
	Result.NumFramesWhileFlipped = BackFrame - FlipFrame - 8;
	Result.NumEqualWhileFlipped = WhileFlipped.NumEqual;
	Result.NumAlteredWhileFlipped = CountForwardWithFlags(ServerRows, ENetPhysPawnCallback::ApplyInput, FlipFrame + 8, BackFrame - 1, AlteredFlag, 0);
	Result.NumFramesAfter = 45;
	Result.NumEqualAfter = After.NumEqual;
	Result.NumOwnerResims = Recorder.NumResims(OwnerWorld) - ResimsBefore[0];
	Result.NumObserverResims = Recorder.NumResims(ObserverWorld) - ResimsBefore[1];
	int32 NumCompared = 0;
	Result.ObserverFirstBeliefWhileFlippedCm = Recorder.MeasureMaxPositionError(ObserverWorld, ServerWorld, Pawn.Index, FlipFrame + 8, BackFrame - 1, ENetPhysPass::First, NumCompared);
	const int32 LastServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Pawn.Index);
	Result.bAllCompared = true;
	Result.bClientsConnected = true;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		Result.RestErrorCm = FMath::Max(Result.RestErrorCm, Recorder.MeasureMaxPositionError(ClientWorld, ServerWorld, Pawn.Index, LastServerFrame - RobustScenes::NumConvergedFrames + 1, LastServerFrame, ENetPhysPass::Last, NumCompared));
		Result.bAllCompared &= NumCompared == RobustScenes::NumConvergedFrames;
		Result.bClientsConnected &= Fixture.IsTickOffsetAssigned(ClientIndex) && Host.DoesBodyExist(Pawn, ClientWorld);
	}
	for (int32 ServerFrame = FlipFrame + 8; ServerFrame < BackFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(ServerWorld, Pawn.Index, ServerFrame, ENetPhysPass::Last, Row))
		{
			/** Per-step quantization puts a body it has taken hold of on the grid of the wire after every step: 1/128 cm for two decimals. */
			const FVector Scaled = Row.Position * 128.0;
			const bool bOnGrid = FMath::Abs(Scaled.X - FMath::RoundToDouble(Scaled.X)) <= 1.0e-3 && FMath::Abs(Scaled.Y - FMath::RoundToDouble(Scaled.Y)) <= 1.0e-3 && FMath::Abs(Scaled.Z - FMath::RoundToDouble(Scaled.Z)) <= 1.0e-3;
			++Result.NumServerRowsWhileFlipped;
			Result.NumServerRowsOnGrid += bOnGrid ? 1 : 0;
		}
	}
	FNetPhysRecorderHash Hash;
	Recorder.AddRowsToHash(Hash, StartFrame);
	Result.Hash = Hash.GetValue();
	Result.NumHashedRows = Hash.GetNumRows();
	Result.bRan = true;
	return Result;
}

void FNetPhysRobustFlipsSpec::LogResult(const TCHAR* Prefix, const FFlipResult& Result)
{
	const FString Key = Prefix;
	LogValue(*(Key + TEXT(".FramesWhileFlipped")), Result.NumFramesWhileFlipped);
	LogValue(*(Key + TEXT(".InputsEqualWhileFlipped")), Result.NumEqualWhileFlipped);
	LogValue(*(Key + TEXT(".InputsAlteredWhileFlipped")), Result.NumAlteredWhileFlipped);
	LogValue(*(Key + TEXT(".InputsEqualAfter")), Result.NumEqualAfter);
	LogValue(*(Key + TEXT(".OwnerResims")), Result.NumOwnerResims);
	LogValue(*(Key + TEXT(".ObserverResims")), Result.NumObserverResims);
	LogValue(*(Key + TEXT(".ObserverFirstBeliefWhileFlippedCm")), Result.ObserverFirstBeliefWhileFlippedCm);
	LogValue(*(Key + TEXT(".RestErrorCm")), Result.RestErrorCm);
	LogValue(*(Key + TEXT(".ClientsConnected")), Result.bClientsConnected ? 1.0 : 0.0);
	LogValue(*(Key + TEXT(".InSnapshotWhileFlipped")), Result.bInSnapshotWhileFlipped ? 1.0 : 0.0);
	LogValue(*(Key + TEXT(".InSnapshotAfter")), Result.bInSnapshotAfter ? 1.0 : 0.0);
	LogValue(*(Key + TEXT(".ServerRowsWhileFlipped")), Result.NumServerRowsWhileFlipped);
	LogValue(*(Key + TEXT(".ServerRowsOnGrid")), Result.NumServerRowsOnGrid);
}

void FNetPhysRobustFlipsSpec::RunFlip(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, const FFlipSetup& Setup, TConstArrayView<FFlip> Flips, const FFlipPins& Pins)
{
	using namespace UE::NetPhysics::Tests;

	const FFlipResult Plain = RunScript(Context, Setup, Flips, /*bFlip*/ false);
	Fixture.TearDown();
	const FFlipResult Flipped = RunScript(Context, Setup, Flips, /*bFlip*/ true);
	LogResult(TEXT("Plain"), Plain);
	LogResult(TEXT("Flipped"), Flipped);
	const bool bSameRows = Plain.Hash == Flipped.Hash && Plain.NumHashedRows == Flipped.NumHashedRows;
	LogValue(TEXT("SameRowsAsWithoutFlip"), bSameRows ? 1.0 : 0.0);
	if (!Check(*MakeId(CaseId, TEXT("Script")), Plain.bRan && Flipped.bRan && Plain.NumEqualAfter == Plain.NumFramesAfter && Plain.bAllCompared,
		FString::Printf(TEXT("both runs were set up (%d, %d); without the flip the server applied the owner's own input on %d of the last %d fed frames, every frame of the end compared: %d (all expected)"), Plain.bRan ? 1 : 0, Flipped.bRan ? 1 : 0, Plain.NumEqualAfter, Plain.NumFramesAfter, Plain.bAllCompared ? 1 : 0)))
	{
		return;
	}
	const bool bJudgeRest = RestRule::IsJudgedHere(CaseId);
	if (bJudgeRest)
	{
		Check(*MakeId(CaseId, TEXT("6")), Plain.RestErrorCm <= RobustScenes::ConvergedCm,
			FString::Printf(TEXT("without the flip, three seconds after the input stopped the clients are at most %.3f cm from the server over the last %d server frames (bound %.1f cm)"), Plain.RestErrorCm, RobustScenes::NumConvergedFrames, RobustScenes::ConvergedCm));
	}
	Check(*MakeId(CaseId, TEXT("1")), bSameRows == Pins.bSameRows,
		FString::Printf(TEXT("the run with the flip gave %s recorder rows as the run without it (pinned: %s)"), bSameRows ? TEXT("the same") : TEXT("other"), Pins.bSameRows ? TEXT("the same") : TEXT("other")));
	Check(*MakeId(CaseId, TEXT("2")), Flipped.NumEqualWhileFlipped == Pins.NumEqualWhileFlipped && Flipped.NumOwnerResims == Pins.NumOwnerResims && Flipped.NumObserverResims == Pins.NumObserverResims,
		FString::Printf(TEXT("between the flips the server applied the owner's own input on %d of %d frames (%d altered), and from the flip on the owner resimulated %d times and the observer %d times (pinned: %d, %d and %d; without the flip %d, %d and %d)"),
			Flipped.NumEqualWhileFlipped, Flipped.NumFramesWhileFlipped, Flipped.NumAlteredWhileFlipped, Flipped.NumOwnerResims, Flipped.NumObserverResims, Pins.NumEqualWhileFlipped, Pins.NumOwnerResims, Pins.NumObserverResims, Plain.NumEqualWhileFlipped, Plain.NumOwnerResims, Plain.NumObserverResims));
	Check(*MakeId(CaseId, TEXT("3")), Flipped.bClientsConnected && Flipped.NumEqualAfter == Flipped.NumFramesAfter,
		FString::Printf(TEXT("after the flip back both clients still have their tick offset and the pawn (%d), and the server applied the owner's own input on %d of the last %d fed frames (connected and all expected)"), Flipped.bClientsConnected ? 1 : 0, Flipped.NumEqualAfter, Flipped.NumFramesAfter));
	if (Pins.bConverges)
	{
		if (bJudgeRest)
		{
			Check(*MakeId(CaseId, TEXT("4")), Flipped.bAllCompared && Flipped.RestErrorCm <= RobustScenes::ConvergedCm,
				FString::Printf(TEXT("three seconds after the input stopped the clients are at most %.3f cm from the server over the last %d server frames (every frame compared: %d; bound %.1f cm)"), Flipped.RestErrorCm, RobustScenes::NumConvergedFrames, Flipped.bAllCompared ? 1 : 0, RobustScenes::ConvergedCm));
		}
	}
	else
	{
		Check(*MakeId(CaseId, TEXT("4")), Flipped.bAllCompared && Flipped.RestErrorCm >= Pins.RestCm / 1.5 && Flipped.RestErrorCm <= Pins.RestCm * 1.5,
			FString::Printf(TEXT("three seconds after the input stopped the farthest client is %.3f cm from the server (pinned at %.1f cm, within a factor of 1.5: outside the convergence bound of %.1f cm)"), Flipped.RestErrorCm, Pins.RestCm, RobustScenes::ConvergedCm));
	}
	Check(*MakeId(CaseId, TEXT("5")), Flipped.bInSnapshotWhileFlipped == Pins.bJoinsSnapshot && !Flipped.bInSnapshotAfter && Flipped.NumServerRowsOnGrid == Plain.NumServerRowsOnGrid,
		FString::Printf(TEXT("the server's component is in the snapshot between the flips: %d, after them: %d (pinned: %d, then out); %d of %d server rows between the flips lie on the grid of two decimals, %d without the flip (the same expected)"), Flipped.bInSnapshotWhileFlipped ? 1 : 0, Flipped.bInSnapshotAfter ? 1 : 0, Pins.bJoinsSnapshot ? 1 : 0, Flipped.NumServerRowsOnGrid, Flipped.NumServerRowsWhileFlipped, Plain.NumServerRowsOnGrid));
	RecorderHash.Add(Plain.NumHashedRows);
	RecorderHash.Add(static_cast<double>(Plain.Hash >> 11));
	RecorderHash.Add(Flipped.NumHashedRows);
	RecorderHash.Add(static_cast<double>(Flipped.Hash >> 11));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
