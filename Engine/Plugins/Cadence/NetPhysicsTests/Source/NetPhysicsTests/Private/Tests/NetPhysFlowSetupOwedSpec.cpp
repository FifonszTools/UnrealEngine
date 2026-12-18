// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "HAL/Platform.h"
#include "Logging/LogVerbosity.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "Misc/CString.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "RewindData.h"
#include "Templates/UniquePtr.h"

#include <atomic>

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::SetupOwed
{

/** A rewind callback that is no network physics callback: after its base it has the members of one in their order and zeroed room behind them, so code that takes it for one reads and writes inside this object. */
struct FForeignRewindCallback : public Chaos::IRewindCallback
{
	virtual void PreProcessInputs_Internal(int32 PhysicsStep) override
	{
		++NumStepsSeen;
	}

	FOnPreProcessInputsInternal FirstDelegate;
	FOnPostProcessInputsInternal SecondDelegate;
	FAddResimulationRequestInternal ThirdDelegate;
	FOnInjectInputsExternal FourthDelegate;
	UWorld* World = nullptr;
	TArray<Chaos::ISimCallbackObject*> Objects;
	uint8 Room[256] = {};
	std::atomic<int32> NumStepsSeen{ 0 };
};

static_assert(STRUCT_OFFSET(FForeignRewindCallback, FirstDelegate) == STRUCT_OFFSET(FNetworkPhysicsCallback, PreProcessInputsInternal), "The foreign callback has to carry its first delegate where a network physics callback has it");
static_assert(STRUCT_OFFSET(FForeignRewindCallback, SecondDelegate) == STRUCT_OFFSET(FNetworkPhysicsCallback, PostProcessInputsInternal), "The foreign callback has to carry its second delegate where a network physics callback has it");
static_assert(STRUCT_OFFSET(FForeignRewindCallback, ThirdDelegate) == STRUCT_OFFSET(FNetworkPhysicsCallback, AddResimulationRequestInternal), "The foreign callback has to carry its third delegate where a network physics callback has it");
static_assert(STRUCT_OFFSET(FForeignRewindCallback, Objects) == STRUCT_OFFSET(FNetworkPhysicsCallback, RewindableCallbackObjects), "The foreign callback has to carry its last member where a network physics callback has it");
static_assert(sizeof(FForeignRewindCallback) >= sizeof(FNetworkPhysicsCallback) + 256, "The foreign callback has to be larger than a network physics callback");


/** How game code overrides one console variable for a session. */
struct FGameOverride
{
	const TCHAR* Name = nullptr;
	/** What the variable holds when the session starts, and the priority it was given at: an ini file or a hotfix. */
	const TCHAR* SessionValue = nullptr;
	EConsoleVariableFlags SessionPriority = ECVF_SetBySystemSettingsIni;
	const TCHAR* OverrideValue = nullptr;
	EConsoleVariableFlags OverridePriority = ECVF_SetByPluginLowPriority;
	/** True: when the session ends the game sets the variable's constructor default at the override's priority. False: it sets nothing. */
	bool bPutsBackDefault = false;
};

/** The variable's value in one form for every way it is read: a float as its shortest decimal. */
inline FString ReadValue(IConsoleVariable& Variable)
{
	return Variable.IsVariableFloat() ? FString::SanitizeFloat(Variable.GetFloat()) : Variable.GetString();
}

/** What a game override left behind, as strings of the variable's value. */
struct FGameOverrideResult
{
	bool bRan = false;
	FString DefaultValue;
	FString BeforeValue;
	FString DuringValue;
	FString AfterValue;
	FString NextSessionValue;
	FString AfterLateHotfixValue;
};

/** True when every component of Value is a whole number of 128ths, within the thousandth of a step the engine's own grid check allows. */
inline bool IsOnTwoDecimalsGrid(const FVector& Value)
{
	const FVector Scaled = Value * 128.0;
	return FMath::Abs(Scaled.X - FMath::RoundToDouble(Scaled.X)) <= 1.0e-3 && FMath::Abs(Scaled.Y - FMath::RoundToDouble(Scaled.Y)) <= 1.0e-3 && FMath::Abs(Scaled.Z - FMath::RoundToDouble(Scaled.Z)) <= 1.0e-3;
}

/** A setting the server and its clients do not share. */
enum class EMismatch : uint8
{
	/** Per-step quantization on every machine: what the quantization mismatches are held against. */
	QuantizationEverywhere,
	QuantizationOnServerOnly,
	QuantizationOnClientsOnly,
	/** Per-step quantization off in every world's ticks at first and turned on mid-run, on the server a second before the clients. */
	QuantizationOnServerFirst,
	/** No compare flag on any machine: what the compare flag mismatch is held against. */
	CompareFlagsNowhere,
	/** The owner compares inputs and states to trigger a rewind, the server and the observer do not. */
	CompareFlagsOnOwnerOnly,
	/** The redundancy counts of the console variables on every machine: what the redundancy mismatch is held against. */
	RedundancyShared,
	/** The server reads four redundant inputs, remote inputs and states where the clients read the defaults. */
	RedundancyOnServerOnly,
};

/** What one run of the mismatch scene measured, from the frame the settings were as the run wants them. */
struct FMismatchResult
{
	bool bRan = false;
	int32 NumOwnerResims = 0;
	int32 NumObserverResims = 0;
	/** The largest distance from the server at the same server frame over the last ten frames, in cm. */
	double OwnerPawnErrorCm = 0.0;
	double ObserverPawnErrorCm = 0.0;
	double OwnerBodyErrorCm = 0.0;
	double ObserverBodyErrorCm = 0.0;
	/** Of the server's last 20 frames of the drive: those on which it applied the input the owner built. */
	int32 NumInputsEqual = 0;
	uint32 OwnerFallbackReasonsSeen = 0;
	uint32 OwnerResultsSeen = 0;
	/** How many entries one message carries: the owner's inputs to the server, the server's remote inputs on the observer, the server's states on the observer. */
	int32 OwnerInputsPerMessage = 0;
	int32 ObserverRemoteInputsPerMessage = 0;
	int32 ObserverStatesPerMessage = 0;
	/** Of the body's 30 steps in the middle of its slide: those that start off the grid of its quantization levels, on the server and on the owner. */
	int32 ServerBodyRowsOffGrid = 0;
	int32 OwnerBodyRowsOffGrid = 0;
};

} // namespace UE::NetPhysics::Tests::SetupOwed

/** Flow.Setup, the rows about where networked physics runs: a standalone world. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSetupOwedSpec, "Flow.Setup", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** SET-08 with the pawn possessed by the world's player as given; its control leaves the pawn without a controller. */
	void RunStandalone(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bPossessed);
	void RunForeignRewindCallback(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** Two sessions in this process, each a fixture of its own: game code overrides the variable in the first and ends it as Override says; with bLateHotfix a hotfix value arrives in the second. */
	UE::NetPhysics::Tests::SetupOwed::FGameOverrideResult RunGameOverride(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const UE::NetPhysics::Tests::SetupOwed::FGameOverride& Override, bool bLateHotfix);
	/** One fixture: a pawn its owner drives for four seconds and then leaves, and a body a scripted force pushes on every machine, with the settings of the server and the clients as Mismatch says. */
	UE::NetPhysics::Tests::SetupOwed::FMismatchResult RunMismatchScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::SetupOwed::EMismatch Mismatch, const TCHAR* Label);
	/** Runs the scene with the settings shared and with the mismatch, and judges the mismatch: no resimulation storm (check .1), and its cost pinned against the shared run (check .2). Returns what the mismatch run measured. */
	UE::NetPhysics::Tests::SetupOwed::FMismatchResult RunMismatch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, UE::NetPhysics::Tests::SetupOwed::EMismatch Shared, UE::NetPhysics::Tests::SetupOwed::EMismatch Mismatch, int32 PinnedExtraResims, double MaxErrorCm);
	/** The override of a shipping cvar mutator: set at low plugin priority, put back to the constructor default; over a session value from an ini or from a hotfix. */
	static UE::NetPhysics::Tests::SetupOwed::FGameOverride MakePutBackOverride(bool bSessionValueIsHotfix);
	/** The override of a shipping hub mutator: set from code on a client and never put back. */
	static UE::NetPhysics::Tests::SetupOwed::FGameOverride MakeNeverPutBackOverride();

	static constexpr int32 StandaloneWorld = 0;
	static constexpr int32 OwnerClient = 0;
	/** Pinned from the first clean run: the resimulations of owner plus observer a mismatch costs over the shared run, and 1.5 times the largest error it left. */
	static constexpr int32 PinnedExtraResimsServerOnly = 0;
	static constexpr int32 PinnedExtraResimsClientsOnly = 0;
	static constexpr int32 PinnedExtraResimsServerFirst = 0;
	static constexpr int32 PinnedExtraResimsCompareFlags = 0;
	static constexpr int32 PinnedExtraResimsRedundancy = 0;
	static constexpr double MaxErrorCmServerOnly = 0.43;
	static constexpr double MaxErrorCmClientsOnly = 0.42;
	static constexpr double MaxErrorCmServerFirst = 0.43;
	static constexpr double MaxErrorCmCompareFlags = 0.082;
	static constexpr double MaxErrorCmRedundancy = 0.082;
	static constexpr int32 ObserverClient = 1;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSetupOwedSpec)

void FNetPhysFlowSetupOwedSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SET-08 Standalone world"), [this, Context]()
		{
			RunStandalone(Context, /*bPossessed*/ true);
		}, ENetPhysHostCapability::Pawn);

		Control(TEXT("SET-08"), { TEXT("SET-08.2") }, [this, Context]()
		{
			RunStandalone(Context, /*bPossessed*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SET-07 Another rewind callback installed before the network physics component"), [this, Context]()
		{
			RunForeignRewindCallback(Context);
		}, ENetPhysHostCapability::Pawn);

		/** Characterization, as the four cases after it: what a setting that the server and its clients do not share costs. */
		Case(TEXT("SET-10a Per-step quantization on the server only"), [this, Context]()
		{
			const SetupOwed::FMismatchResult Result = RunMismatch(Context, TEXT("SET-10a"), SetupOwed::EMismatch::QuantizationEverywhere, SetupOwed::EMismatch::QuantizationOnServerOnly, PinnedExtraResimsServerOnly, MaxErrorCmServerOnly);
			Check(TEXT("SET-10a.Script"), Result.ServerBodyRowsOffGrid == 0 && Result.OwnerBodyRowsOffGrid == 30, FString::Printf(TEXT("the mismatch is in force: of 30 steps of its slide the body starts %d off its grid on the server (none expected) and %d on the owner (all expected)"), Result.ServerBodyRowsOffGrid, Result.OwnerBodyRowsOffGrid));
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SET-10b Per-step quantization on the clients only"), [this, Context]()
		{
			const SetupOwed::FMismatchResult Result = RunMismatch(Context, TEXT("SET-10b"), SetupOwed::EMismatch::QuantizationEverywhere, SetupOwed::EMismatch::QuantizationOnClientsOnly, PinnedExtraResimsClientsOnly, MaxErrorCmClientsOnly);
			Check(TEXT("SET-10b.Script"), Result.ServerBodyRowsOffGrid == 30 && Result.OwnerBodyRowsOffGrid == 0, FString::Printf(TEXT("the mismatch is in force: of 30 steps of its slide the body starts %d off its grid on the server (all expected) and %d on the owner (none expected)"), Result.ServerBodyRowsOffGrid, Result.OwnerBodyRowsOffGrid));
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SET-10c Per-step quantization turned on mid-run, a second earlier on the server"), [this, Context]()
		{
			const SetupOwed::FMismatchResult Result = RunMismatch(Context, TEXT("SET-10c"), SetupOwed::EMismatch::QuantizationEverywhere, SetupOwed::EMismatch::QuantizationOnServerFirst, PinnedExtraResimsServerFirst, MaxErrorCmServerFirst);
			/** The scene makes what snaps on demand and only while the variable is on, and a body registers when its physics state is created: a client that made the body in a tick with the variable off never snaps it, the server made it outside its ticks and does. */
			Check(TEXT("SET-10c.3"), Result.ServerBodyRowsOffGrid == 0 && Result.OwnerBodyRowsOffGrid == 30, FString::Printf(TEXT("pinned: a second and more after the variable was turned on in every world, of 30 steps of its slide the body starts %d off its grid on the server (none) and %d on the owner (all 30: turning the variable on does not reach a body that exists)"), Result.ServerBodyRowsOffGrid, Result.OwnerBodyRowsOffGrid));
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SET-10e Redundancy counts of four on the server only"), [this, Context]()
		{
			const SetupOwed::FMismatchResult Result = RunMismatch(Context, TEXT("SET-10e"), SetupOwed::EMismatch::RedundancyShared, SetupOwed::EMismatch::RedundancyOnServerOnly, PinnedExtraResimsRedundancy, MaxErrorCmRedundancy);
			Check(TEXT("SET-10e.Script"), Result.ObserverRemoteInputsPerMessage == 5 && Result.ObserverStatesPerMessage == 5, FString::Printf(TEXT("the mismatch is in force: the observer gets %d remote inputs and %d states per message, the server's four redundant ones and one expected for both"), Result.ObserverRemoteInputsPerMessage, Result.ObserverStatesPerMessage));
			Check(TEXT("SET-10e.3"), Result.OwnerInputsPerMessage == 3, FString::Printf(TEXT("pinned: the owner sends %d inputs per message, 3 whatever either side's redundant input count says"), Result.OwnerInputsPerMessage));
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SET-10d Compare flags on the owner only"), [this, Context]()
		{
			RunMismatch(Context, TEXT("SET-10d"), SetupOwed::EMismatch::CompareFlagsNowhere, SetupOwed::EMismatch::CompareFlagsOnOwnerOnly, PinnedExtraResimsCompareFlags, MaxErrorCmCompareFlags);
		}, ENetPhysHostCapability::Pawn);
	});

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SET-11a An override put back to the engine default over an ini value"), [this, Context]()
		{
			const SetupOwed::FGameOverrideResult Result = RunGameOverride(Context, MakePutBackOverride(/*bSessionValueIsHotfix*/ false), /*bLateHotfix*/ false);
			Check(TEXT("SET-11a.1"), Result.bRan && Result.AfterValue == Result.BeforeValue, FString::Printf(TEXT("the variable holds %s after the session and held %s before it, the same expected (%s during the override)"), *Result.AfterValue, *Result.BeforeValue, *Result.DuringValue));
		});

		/** Characterization: the override takes, the put-back leaves the engine default in the place of the ini value, and the next session starts with it. */
		Case(TEXT("SET-11b An override put back to the engine default over an ini value, pinned"), [this, Context]()
		{
			const SetupOwed::FGameOverride Override = MakePutBackOverride(/*bSessionValueIsHotfix*/ false);
			const SetupOwed::FGameOverrideResult Result = RunGameOverride(Context, Override, /*bLateHotfix*/ false);
			Check(TEXT("SET-11b.1"), Result.bRan && Result.BeforeValue == Override.SessionValue && Result.DuringValue == Override.OverrideValue && Result.AfterValue == Result.DefaultValue && Result.NextSessionValue == Result.DefaultValue && Result.DefaultValue != Override.SessionValue,
				FString::Printf(TEXT("pinned: before %s (the ini value %s), during %s (the override %s), after %s and in the next session %s (both the engine default %s)"), *Result.BeforeValue, Override.SessionValue, *Result.DuringValue, Override.OverrideValue, *Result.AfterValue, *Result.NextSessionValue, *Result.DefaultValue));
		});

		Case(TEXT("SET-11c An override put back to the engine default over a hotfix value"), [this, Context]()
		{
			const SetupOwed::FGameOverride Override = MakePutBackOverride(/*bSessionValueIsHotfix*/ true);
			const SetupOwed::FGameOverrideResult Result = RunGameOverride(Context, Override, /*bLateHotfix*/ false);
			Check(TEXT("SET-11c.1"), Result.bRan && Result.AfterValue == Result.BeforeValue && Result.NextSessionValue == Result.BeforeValue, FString::Printf(TEXT("the variable holds %s after the session and %s in the next one, and held %s before, the same expected"), *Result.AfterValue, *Result.NextSessionValue, *Result.BeforeValue));
			/** Characterization: a hotfix value outranks the override's priority, so the override never takes and the game runs the session without it. */
			Check(TEXT("SET-11c.2"), Result.bRan && Result.DuringValue == Override.SessionValue, FString::Printf(TEXT("pinned: during the override the variable holds %s, the hotfix value %s and not the override %s"), *Result.DuringValue, Override.SessionValue, Override.OverrideValue));
		});

		Case(TEXT("SET-11d An override from code that is never put back"), [this, Context]()
		{
			const SetupOwed::FGameOverrideResult Result = RunGameOverride(Context, MakeNeverPutBackOverride(), /*bLateHotfix*/ false);
			Check(TEXT("SET-11d.1"), Result.bRan && Result.AfterValue == Result.BeforeValue, FString::Printf(TEXT("the variable holds %s after the session and held %s before it, the same expected (%s during the override)"), *Result.AfterValue, *Result.BeforeValue, *Result.DuringValue));
		});

		/** Characterization: the override stays for the next session of the process, and a hotfix value that arrives then is refused with the engine's warning. */
		Case(TEXT("SET-11e An override from code that is never put back, pinned"), [this, Context]()
		{
			const SetupOwed::FGameOverride Override = MakeNeverPutBackOverride();
			AddExpectedMessagePlain(TEXT("was ignored as it is lower priority than the previous 'SetByCode'"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			const SetupOwed::FGameOverrideResult Result = RunGameOverride(Context, Override, /*bLateHotfix*/ true);
			Check(TEXT("SET-11e.1"), Result.bRan && Result.DuringValue == Override.OverrideValue && Result.AfterValue == Override.OverrideValue && Result.NextSessionValue == Override.OverrideValue && Result.AfterLateHotfixValue == Override.OverrideValue,
				FString::Printf(TEXT("pinned: before %s, during %s, after %s, in the next session %s and after a hotfix value arrived there %s (the override %s throughout)"), *Result.BeforeValue, *Result.DuringValue, *Result.AfterValue, *Result.NextSessionValue, *Result.AfterLateHotfixValue, Override.OverrideValue));
		});
	});
}

void FNetPhysFlowSetupOwedSpec::RunStandalone(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bPossessed)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.Worlds.bStandalone = true;
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	const double DropHeight = 200.0;
	BodyParams.Location = FVector(0.0, 400.0, DropHeight + Host.GetBodyHalfHeight());
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	FNetPhysPawnParams PawnParams;
	PawnParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	PawnParams.OwnerClient = INDEX_NONE;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnParams);
	if (!Check(TEXT("Setup.Spawn"), Body.IsValid() && Pawn.IsValid(), TEXT("the host spawned a body and a pawn in the standalone world")) || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	if (bPossessed)
	{
		Host.PossessPawnByLocalPlayer(Pawn);
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(StandaloneWorld);
	FNetPhysStateRow PawnStartRow;
	const int32 NumFrames = 150;
	TickWithChangingInput(Fixture, Pawn, StandaloneWorld, NumFrames, /*bDriving*/ true);
	const int32 EndFrame = Fixture.GetUpcomingServerFrame(StandaloneWorld) - 1;

	FNetPhysStateRow BodyRow;
	const bool bHasBodyRow = Recorder.FindState(StandaloneWorld, Body.Index, EndFrame, ENetPhysPass::Last, BodyRow);
	const bool bFell = bHasBodyRow && BodyRow.Position.Z < Host.GetBodyHalfHeight() + 2.0 && BodyRow.LinearVelocity.Size() < 1.0;
	LogValue(TEXT("StepsInFrames"), EndFrame - StartFrame + 1);
	LogValue(TEXT("BodyEndZ"), BodyRow.Position.Z);
	Check(TEXT("SET-08.1"), bFell && EndFrame - StartFrame + 1 == NumFrames,
		FString::Printf(TEXT("the world ran %d physics steps in %d frames (one per frame expected) and the body dropped from %.0f cm rests on the floor: centre at z %.2f (half its height, %.1f, expected) at %.2f cm/s"),
			EndFrame - StartFrame + 1, NumFrames, DropHeight, BodyRow.Position.Z, Host.GetBodyHalfHeight(), BodyRow.LinearVelocity.Size()));

	FNetPhysStateRow PawnEndRow;
	const bool bHasPawnRows = Recorder.FindState(StandaloneWorld, Pawn.Index, StartFrame, ENetPhysPass::Last, PawnStartRow) && Recorder.FindState(StandaloneWorld, Pawn.Index, EndFrame, ENetPhysPass::Last, PawnEndRow);
	const double PawnTravelCm = bHasPawnRows ? PawnEndRow.Position.X - PawnStartRow.Position.X : 0.0;
	const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Pawn, StandaloneWorld);
	const int32 JudgedFrames = 60;
	const int32 FramesWithoutOneInput = CountFramesWithoutExactlyOne(Rows, ENetPhysPawnCallback::BuildInput, EndFrame - JudgedFrames + 1, EndFrame);
	const FNetPhysPawnStatus Status = Host.GetPawnStatus(Pawn, StandaloneWorld);
	LogValue(TEXT("PawnTravelCm"), PawnTravelCm);
	LogValue(TEXT("BuildInputRows"), Count(Rows, ENetPhysPawnCallback::BuildInput, EStep::Any));
	LogValue(TEXT("ApplyInputRows"), Count(Rows, ENetPhysPawnCallback::ApplyInput, EStep::Any));
	LogValue(TEXT("BuildStateRows"), Count(Rows, ENetPhysPawnCallback::BuildState, EStep::Any));
	LogValue(TEXT("PhysicsThreadIsServer"), Status.bPhysicsThreadIsServer ? 1.0 : 0.0);
	LogValue(TEXT("HasInputHistory"), Status.bHasInputHistory ? 1.0 : 0.0);
	/** The pawn travelled 3560 cm under the driving input in the first clean run; the floor is two thirds of that. */
	const double MinPawnTravelCm = 2370.0;
	Check(TEXT("SET-08.2"), Status.bHasPhysicsThreadHalf && Status.bIsLocallyControlled && Status.bPhysicsThreadIsLocallyControlled && FramesWithoutOneInput == 0 && PawnTravelCm >= MinPawnTravelCm,
		FString::Printf(TEXT("the network physics component has a physics thread half (%d) and is locally controlled on the game thread (%d) and on the physics thread (%d); %d of its last %d frames are without exactly one built input (none expected); the pawn travelled %.2f cm under its input, at least %.0f expected"),
			Status.bHasPhysicsThreadHalf ? 1 : 0, Status.bIsLocallyControlled ? 1 : 0, Status.bPhysicsThreadIsLocallyControlled ? 1 : 0, FramesWithoutOneInput, JudgedFrames, PawnTravelCm, MinPawnTravelCm));

	const ENetPhysPawnChannel Channels[] = { ENetPhysPawnChannel::LegacyStates, ENetPhysPawnChannel::LegacyRemoteInputs, ENetPhysPawnChannel::LegacyOwnerInputs, ENetPhysPawnChannel::LegacyClientInputs, ENetPhysPawnChannel::LegacyImportantInputs, ENetPhysPawnChannel::LegacyImportantStates };
	int32 NumChannelEntries = 0;
	for (const ENetPhysPawnChannel Channel : Channels)
	{
		NumChannelEntries += Host.GetPawnChannelEntries(Pawn, StandaloneWorld, Channel).Num();
	}
	const UWorld* World = Fixture.GetWorld(StandaloneWorld);
	const bool bHasNetDriver = World != nullptr && World->GetNetDriver() != nullptr;
	const APlayerController* PlayerController = Fixture.GetLocalPlayerController(StandaloneWorld);
	const bool bOffsetAssigned = PlayerController != nullptr && PlayerController->GetNetworkPhysicsTickOffsetAssigned();
	LogValue(TEXT("ChannelEntries"), NumChannelEntries);
	LogValue(TEXT("TickOffsetAssigned"), bOffsetAssigned ? 1.0 : 0.0);
	Check(TEXT("SET-08.3"), NumChannelEntries == 0 && !bHasNetDriver,
		FString::Printf(TEXT("the component's replicated properties and call parameters hold %d inputs and states (none expected: nothing is sent), and the world has a net driver %d (none expected)"), NumChannelEntries, bHasNetDriver ? 1 : 0));

	const int32 NumResims = Recorder.NumResims(StandaloneWorld);
	const bool bHasRewindData = FNetPhysFixture::HasRewindData(World);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("HasRewindData"), bHasRewindData ? 1.0 : 0.0);
	LogValue(TEXT("HasRewindCallback"), FNetPhysFixture::HasRewindCallback(World) ? 1.0 : 0.0);
	Check(TEXT("SET-08.4"), NumResims == 0, FString::Printf(TEXT("the standalone world resimulated %d times in %d frames, none expected"), NumResims, NumFrames));

	Recorder.AddRowsToHash(RecorderHash, StartFrame);
	AddToHash(RecorderHash, Rows, StartFrame, StartFrame);
	RecorderHash.Add(NumChannelEntries);
	RecorderHash.Add(bHasRewindData ? 1 : 0);
	RecorderHash.Add(bOffsetAssigned ? 1 : 0);
}

void FNetPhysFlowSetupOwedSpec::RunForeignRewindCallback(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	/** One standalone world: the only code that takes the solver's rewind callback for a network physics callback there is the component's physics thread half. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.Worlds.bStandalone = true;
	/** SET-07.2: the component of the one pawn says once that it cannot use the solver's rewind callback, and the case fails when the warning does not come. */
	AddExpectedMessagePlain(TEXT("can't set up because the solver's rewind callback is not a FNetworkPhysicsCallback"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	UWorld* World = Fixture.GetWorld(StandaloneWorld);
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr;
	if (!Check(TEXT("Setup.Solver"), Solver != nullptr && Solver->GetRewindCallback() != nullptr, TEXT("the standalone world has a solver with the engine's rewind callback")))
	{
		return;
	}
	/** The solver owns the callback until the world goes; the pointer is read while the fixture is up. */
	TUniquePtr<SetupOwed::FForeignRewindCallback> OwnedCallback = MakeUnique<SetupOwed::FForeignRewindCallback>();
	const SetupOwed::FForeignRewindCallback* Foreign = OwnedCallback.Get();
	Solver->SetRewindCallback(TUniquePtr<Chaos::IRewindCallback>(MoveTemp(OwnedCallback)));

	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams PawnParams;
	PawnParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	PawnParams.OwnerClient = INDEX_NONE;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnParams);
	if (!Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned a pawn in the standalone world")) || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Host.PossessPawnByLocalPlayer(Pawn);
	TickWithChangingInput(Fixture, Pawn, StandaloneWorld, 60);

	const int32 NumBound = (Foreign->FirstDelegate.IsBound() ? 1 : 0) + (Foreign->SecondDelegate.IsBound() ? 1 : 0) + (Foreign->ThirdDelegate.IsBound() ? 1 : 0);
	const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Pawn, StandaloneWorld);
	const FNetPhysPawnStatus Status = Host.GetPawnStatus(Pawn, StandaloneWorld);
	LogValue(TEXT("ForeignDelegatesBound"), NumBound);
	LogValue(TEXT("ForeignStepsSeen"), Foreign->NumStepsSeen.load());
	LogValue(TEXT("HasPhysicsThreadHalf"), Status.bHasPhysicsThreadHalf ? 1.0 : 0.0);
	LogValue(TEXT("BuildInputRows"), Count(Rows, ENetPhysPawnCallback::BuildInput, EStep::Any));
	LogValue(TEXT("SimulateRows"), Count(Rows, ENetPhysPawnCallback::Simulate, EStep::Any));
	Check(TEXT("SET-07.Script"), Foreign->NumStepsSeen.load() >= 60 && Status.bHasPhysicsThreadHalf, FString::Printf(TEXT("the solver called the foreign rewind callback on %d steps (at least 60 expected) and the component has a physics thread half (%d)"), Foreign->NumStepsSeen.load(), Status.bHasPhysicsThreadHalf ? 1 : 0));
	Check(TEXT("SET-07.1"), NumBound == 0, FString::Printf(TEXT("the component bound %d of its three delegates into the foreign rewind callback, which is no network physics callback; none expected"), NumBound));
	RecorderHash.Add(NumBound);
}

UE::NetPhysics::Tests::SetupOwed::FMismatchResult FNetPhysFlowSetupOwedSpec::RunMismatchScene(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::SetupOwed::EMismatch Mismatch, const TCHAR* Label)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using SetupOwed::EMismatch;

	SetupOwed::FMismatchResult Result;
	const bool bRedundancy = Mismatch == EMismatch::RedundancyShared || Mismatch == EMismatch::RedundancyOnServerOnly;
	const TCHAR* RedundancyNames[] = { TEXT("np2.Resim.RedundantInputs"), TEXT("np2.Resim.RedundantRemoteInputs"), TEXT("np2.Resim.RedundantStates") };
	const TCHAR* RedundancyDefaults[] = { TEXT("2"), TEXT("1"), TEXT("0") };
	const bool bCompareFlags = Mismatch == EMismatch::CompareFlagsNowhere || Mismatch == EMismatch::CompareFlagsOnOwnerOnly || bRedundancy;
	const bool bTurnedOnMidRun = Mismatch == EMismatch::QuantizationOnServerFirst;
	const TCHAR* QuantizationName = TEXT("np2.Quantization.Enabled");
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!bCompareFlags)
	{
		/** On while the worlds are made, so every scene has what snaps; a world that is to run without it gets the variable turned off for its ticks. */
		Options.CVars.Add({ QuantizationName, TEXT("1") });
	}
	if (Mismatch == EMismatch::RedundancyOnServerOnly)
	{
		for (const TCHAR* RedundancyName : RedundancyNames)
		{
			Options.CVars.Add({ RedundancyName, TEXT("4") });
		}
	}
	if (!Fixture.SetUp(*this, Options))
	{
		return Result;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const bool bServerStartsOff = Mismatch == EMismatch::QuantizationOnClientsOnly || bTurnedOnMidRun;
	const bool bClientsStartOff = Mismatch == EMismatch::QuantizationOnServerOnly || bTurnedOnMidRun;
	if (bServerStartsOff)
	{
		Fixture.SetWorldCVar(FNetPhysFixture::ServerWorldIndex, QuantizationName, TEXT("0"));
	}
	if (bClientsStartOff)
	{
		Fixture.SetWorldCVar(OwnerWorld, QuantizationName, TEXT("0"));
		Fixture.SetWorldCVar(ObserverWorld, QuantizationName, TEXT("0"));
	}

	if (Mismatch == EMismatch::RedundancyOnServerOnly)
	{
		/** A component reads the three counts when it is constructed: on the server when the case spawns the pawn, with the fixture's value of four; on a client inside the client's tick, with the engine defaults. */
		for (int32 NameIndex = 0; NameIndex < UE_ARRAY_COUNT(RedundancyNames); ++NameIndex)
		{
			Fixture.SetWorldCVar(OwnerWorld, RedundancyNames[NameIndex], RedundancyDefaults[NameIndex]);
			Fixture.SetWorldCVar(ObserverWorld, RedundancyNames[NameIndex], RedundancyDefaults[NameIndex]);
		}
	}

	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 800.0, Host.GetBodyHalfHeight() + 1.0);
	BodyParams.LocationQuantization = EVectorQuantization::RoundTwoDecimals;
	BodyParams.VelocityQuantization = EVectorQuantization::RoundTwoDecimals;
	BodyParams.RotationQuantization = ERotatorQuantization::ShortComponents;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	FNetPhysPawnParams PawnParams;
	PawnParams.OwnerClient = OwnerClient;
	PawnParams.bRaiseQuantization = true;
	const FNetPhysBodyId Pawn = SpawnPawnAndWait(*this, PawnParams);
	if (!Pawn.IsValid())
	{
		return Result;
	}
	Fixture.TickPhysicsFrames(30);
	if (Mismatch == EMismatch::CompareFlagsOnOwnerOnly)
	{
		Host.SetPawnCompareFlags(Pawn, OwnerWorld, /*bCompareInput*/ true, /*bCompareState*/ true, /*bCompareStateIncludeSimProxies*/ false);
	}

	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	FNetPhysScriptedForce Push;
	Push.BodyIndex = Body.Index;
	Push.Acceleration = FVector(1000.0, 0.0, 0.0);
	Push.StartServerFrame = StartFrame + 30;
	Push.EndServerFrame = StartFrame + 90;
	Recorder.AddScriptedForce(Push);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	Fixture.ResetStatusSummaries();

	/** Four seconds of driving; a run that turns quantization on mid-run does it on the server after one second and on the clients after two. */
	const int32 TurnOnFrame = 30;
	const int32 StaggerFrames = 30;
	const int32 DriveFrames = 120;
	for (int32 Frame = 0; Frame < DriveFrames; ++Frame)
	{
		if (bTurnedOnMidRun && Frame == TurnOnFrame)
		{
			Fixture.SetWorldCVar(FNetPhysFixture::ServerWorldIndex, QuantizationName, TEXT("1"));
		}
		if (bTurnedOnMidRun && Frame == TurnOnFrame + StaggerFrames)
		{
			Fixture.SetWorldCVar(OwnerWorld, QuantizationName, TEXT("1"));
			Fixture.SetWorldCVar(ObserverWorld, QuantizationName, TEXT("1"));
		}
		TickWithChangingInput(Fixture, Pawn, OwnerWorld, 1, /*bDriving*/ true);
	}
	Result.NumInputsEqual = CompareLastInputs(Fixture, Pawn, OwnerWorld, 20).NumEqual;
	Result.OwnerInputsPerMessage = Host.GetPawnChannelSize(Pawn, OwnerWorld, ENetPhysPawnChannel::LegacyClientInputs);
	Result.ObserverRemoteInputsPerMessage = Host.GetPawnChannelSize(Pawn, ObserverWorld, ENetPhysPawnChannel::LegacyRemoteInputs);
	Result.ObserverStatesPerMessage = Host.GetPawnChannelSize(Pawn, ObserverWorld, ENetPhysPawnChannel::LegacyStates);
	Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D::ZeroVector);
	Fixture.TickFrames(90);

	Result.NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	Result.NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index);
	int32 NumFramesCompared = 0;
	Result.OwnerPawnErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Pawn.Index, LatestServerFrame - 9, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	Result.bRan = NumFramesCompared > 0;
	Result.ObserverPawnErrorCm = Recorder.MeasureMaxPositionError(ObserverWorld, FNetPhysFixture::ServerWorldIndex, Pawn.Index, LatestServerFrame - 9, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	Result.bRan &= NumFramesCompared > 0;
	Result.OwnerBodyErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - 9, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	Result.bRan &= NumFramesCompared > 0;
	Result.ObserverBodyErrorCm = Recorder.MeasureMaxPositionError(ObserverWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - 9, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	Result.bRan &= NumFramesCompared > 0;
	for (int32 ServerFrame = StartFrame + 60; ServerFrame < StartFrame + 90; ++ServerFrame)
	{
		FNetPhysStateRow ServerRow;
		FNetPhysStateRow OwnerRow;
		const bool bServerOnGrid = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, ServerRow) && SetupOwed::IsOnTwoDecimalsGrid(ServerRow.Position) && SetupOwed::IsOnTwoDecimalsGrid(ServerRow.LinearVelocity);
		const bool bOwnerOnGrid = Recorder.FindState(OwnerWorld, Body.Index, ServerFrame, ENetPhysPass::Last, OwnerRow) && SetupOwed::IsOnTwoDecimalsGrid(OwnerRow.Position) && SetupOwed::IsOnTwoDecimalsGrid(OwnerRow.LinearVelocity);
		Result.ServerBodyRowsOffGrid += bServerOnGrid ? 0 : 1;
		Result.OwnerBodyRowsOffGrid += bOwnerOnGrid ? 0 : 1;
	}
	const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Pawn, OwnerClient);
	Result.OwnerFallbackReasonsSeen = Summary.FallbackReasonsSeen;
	Result.OwnerResultsSeen = Summary.ResultsSeen;

	FNetPhysStateRow PawnStartRow;
	FNetPhysStateRow PawnEndRow;
	const bool bPawnTravelled = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, StartFrame, ENetPhysPass::Last, PawnStartRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, LatestServerFrame, ENetPhysPass::Last, PawnEndRow)
		&& FVector::Dist(PawnStartRow.Position, PawnEndRow.Position) > 500.0;
	Check(TEXT("SET-10.Script"), Result.bRan && bPawnTravelled, FString::Printf(TEXT("%s: every machine recorded the pawn and the body to the end, and the pawn travelled %.0f cm on the server (more than 500 expected)"), Label, FVector::Dist(PawnStartRow.Position, PawnEndRow.Position)));

	UE_LOGF(LogNetPhysicsTests, Display, "Mismatch Path=%ls Run=%ls OwnerResims=%d ObserverResims=%d OwnerPawnErrorCm=%.4f ObserverPawnErrorCm=%.4f OwnerBodyErrorCm=%.4f ObserverBodyErrorCm=%.4f InputsEqual=%d OwnerFallbackReasons=0x%x OwnerResults=0x%x OwnerInputsPerMessage=%d ObserverRemoteInputsPerMessage=%d ObserverStatesPerMessage=%d ServerBodyRowsOffGrid=%d OwnerBodyRowsOffGrid=%d",
		*GetTestFullName(), Label, Result.NumOwnerResims, Result.NumObserverResims, Result.OwnerPawnErrorCm, Result.ObserverPawnErrorCm, Result.OwnerBodyErrorCm, Result.ObserverBodyErrorCm, Result.NumInputsEqual, Result.OwnerFallbackReasonsSeen, Result.OwnerResultsSeen, Result.OwnerInputsPerMessage, Result.ObserverRemoteInputsPerMessage, Result.ObserverStatesPerMessage, Result.ServerBodyRowsOffGrid, Result.OwnerBodyRowsOffGrid);
	RecorderHash.Add(Result.OwnerInputsPerMessage);
	RecorderHash.Add(Result.ObserverRemoteInputsPerMessage);
	RecorderHash.Add(Result.ObserverStatesPerMessage);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
	return Result;
}

UE::NetPhysics::Tests::SetupOwed::FMismatchResult FNetPhysFlowSetupOwedSpec::RunMismatch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, UE::NetPhysics::Tests::SetupOwed::EMismatch Shared, UE::NetPhysics::Tests::SetupOwed::EMismatch Mismatch, int32 PinnedExtraResims, double MaxErrorCm)
{
	using namespace UE::NetPhysics::Tests;

	const SetupOwed::FMismatchResult SharedRun = RunMismatchScene(Context, Shared, TEXT("shared"));
	Fixture.TearDown();
	const SetupOwed::FMismatchResult MismatchRun = RunMismatchScene(Context, Mismatch, TEXT("mismatch"));
	if (!SharedRun.bRan || !MismatchRun.bRan)
	{
		return SetupOwed::FMismatchResult();
	}
	const int32 NumSharedResims = SharedRun.NumOwnerResims + SharedRun.NumObserverResims;
	const int32 NumMismatchResims = MismatchRun.NumOwnerResims + MismatchRun.NumObserverResims;
	const double LargestErrorCm = FMath::Max(FMath::Max(MismatchRun.OwnerPawnErrorCm, MismatchRun.ObserverPawnErrorCm), FMath::Max(MismatchRun.OwnerBodyErrorCm, MismatchRun.ObserverBodyErrorCm));
	LogValue(TEXT("SharedResims"), NumSharedResims);
	LogValue(TEXT("MismatchResims"), NumMismatchResims);
	LogValue(TEXT("MismatchLargestErrorCm"), LargestErrorCm);
	LogValue(TEXT("MismatchInputsEqual"), MismatchRun.NumInputsEqual);

	/** Seven seconds on two clients: a resimulation on one frame in ten of each would be 42. */
	const int32 StormResims = 42;
	Check(*FString::Printf(TEXT("%s.1"), IdPrefix), NumMismatchResims < StormResims && MismatchRun.NumInputsEqual == 20,
		FString::Printf(TEXT("with the mismatch owner and observer resimulated %d times in seven seconds (fewer than %d expected: no storm; %d with the settings shared), and the server applied the owner's input on %d of its last 20 driven frames (20 expected)"), NumMismatchResims, StormResims, NumSharedResims, MismatchRun.NumInputsEqual));
	Check(*FString::Printf(TEXT("%s.2"), IdPrefix), NumMismatchResims - NumSharedResims == PinnedExtraResims && LargestErrorCm <= MaxErrorCm,
		FString::Printf(TEXT("pinned: the mismatch costs %d resimulations more than the shared settings (%d pinned) and leaves the pawn and the body at most %.4f cm from the server's at rest (ceiling %.4f; owner pawn %.4f, observer pawn %.4f, owner body %.4f, observer body %.4f)"),
			NumMismatchResims - NumSharedResims, PinnedExtraResims, LargestErrorCm, MaxErrorCm, MismatchRun.OwnerPawnErrorCm, MismatchRun.ObserverPawnErrorCm, MismatchRun.OwnerBodyErrorCm, MismatchRun.ObserverBodyErrorCm));
	return MismatchRun;
}

UE::NetPhysics::Tests::SetupOwed::FGameOverride FNetPhysFlowSetupOwedSpec::MakePutBackOverride(bool bSessionValueIsHotfix)
{
	UE::NetPhysics::Tests::SetupOwed::FGameOverride Override;
	Override.Name = TEXT("p.RenderInterp.ErrorCorrectionDuration");
	Override.SessionValue = TEXT("0.25");
	Override.SessionPriority = bSessionValueIsHotfix ? ECVF_SetByHotfix : ECVF_SetBySystemSettingsIni;
	Override.OverrideValue = TEXT("0.05");
	Override.OverridePriority = ECVF_SetByPluginLowPriority;
	Override.bPutsBackDefault = true;
	return Override;
}

UE::NetPhysics::Tests::SetupOwed::FGameOverride FNetPhysFlowSetupOwedSpec::MakeNeverPutBackOverride()
{
	/** The shipping mutator turns the tick offset handshake off this way; every fixture pins that variable, so the shape is replayed on one no fixture sets. */
	UE::NetPhysics::Tests::SetupOwed::FGameOverride Override;
	Override.Name = TEXT("np2.Resim.RedundantRemoteInputs");
	Override.SessionValue = TEXT("2");
	Override.SessionPriority = ECVF_SetBySystemSettingsIni;
	Override.OverrideValue = TEXT("0");
	Override.OverridePriority = ECVF_SetByCode;
	Override.bPutsBackDefault = false;
	return Override;
}

UE::NetPhysics::Tests::SetupOwed::FGameOverrideResult FNetPhysFlowSetupOwedSpec::RunGameOverride(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const UE::NetPhysics::Tests::SetupOwed::FGameOverride& Override, bool bLateHotfix)
{
	using namespace UE::NetPhysics::Tests;

	SetupOwed::FGameOverrideResult Result;
	IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Override.Name, /*bTrackFrequentCalls*/ false);
	const uint32 OriginalPriority = Variable ? (static_cast<uint32>(Variable->GetFlags()) & ECVF_SetByMask) : 0;
	const FString OriginalValue = Variable ? Variable->GetString() : FString();
	/** The case sets the variable at an ini priority and takes that away again; a process that already holds it at that priority or above would not come back as it was. */
	if (!Check(TEXT("Setup.Variable"), Variable != nullptr && OriginalPriority < static_cast<uint32>(ECVF_SetBySystemSettingsIni),
		FString::Printf(TEXT("the console variable %s exists and this process holds it below ini priority (priority 0x%08x)"), Override.Name, OriginalPriority)))
	{
		return Result;
	}
	CA_ASSUME(Variable != nullptr);
	Result.DefaultValue = Variable->IsVariableFloat() ? FString::SanitizeFloat(FCString::Atof(*Variable->GetDefaultValue())) : Variable->GetDefaultValue();
	Variable->Set(Override.SessionValue, Override.SessionPriority);

	/** The first session: the game overrides the variable when it starts and ends it its own way. */
	if (Fixture.SetUp(*this, MakeFixtureOptions(Context)) && Fixture.TickUntilSynced())
	{
		Result.BeforeValue = SetupOwed::ReadValue(*Variable);
		const FString ValueToPutBack = Variable->GetDefaultValue();
		Variable->Set(Override.OverrideValue, Override.OverridePriority);
		Result.DuringValue = SetupOwed::ReadValue(*Variable);
		Fixture.TickFrames(30);
		if (Override.bPutsBackDefault)
		{
			Variable->Set(*ValueToPutBack, Override.OverridePriority);
		}
		Result.AfterValue = SetupOwed::ReadValue(*Variable);
		Fixture.TearDown();

		/** The next session of the same process. */
		if (Fixture.SetUp(*this, MakeFixtureOptions(Context)) && Fixture.TickUntilSynced())
		{
			Result.NextSessionValue = SetupOwed::ReadValue(*Variable);
			if (bLateHotfix)
			{
				Variable->Set(Override.SessionValue, ECVF_SetByHotfix);
				Result.AfterLateHotfixValue = SetupOwed::ReadValue(*Variable);
			}
			Fixture.TickFrames(30);
			Result.bRan = true;
		}
		Fixture.TearDown();
	}

	/** Every priority the case set is taken away again, the highest first. */
	Variable->Unset(ECVF_SetByCode);
	Variable->Unset(ECVF_SetByHotfix);
	Variable->Unset(ECVF_SetByPluginLowPriority);
	Variable->Unset(ECVF_SetBySystemSettingsIni);
	const uint32 RestoredPriority = static_cast<uint32>(Variable->GetFlags()) & ECVF_SetByMask;
	Check(TEXT("Setup.Restored"), Variable->GetString() == OriginalValue && RestoredPriority == OriginalPriority,
		FString::Printf(TEXT("after the case the console variable %s holds %s at priority 0x%08x, as before it (%s at 0x%08x)"), Override.Name, *Variable->GetString(), RestoredPriority, *OriginalValue, OriginalPriority));

	UE_LOGF(LogNetPhysicsTests, Display, "GameOverride Path=%ls Variable=%ls Default=%ls Before=%ls During=%ls After=%ls NextSession=%ls AfterLateHotfix=%ls", *GetTestFullName(), Override.Name,
		*Result.DefaultValue, *Result.BeforeValue, *Result.DuringValue, *Result.AfterValue, *Result.NextSessionValue, *Result.AfterLateHotfixValue);
	RecorderHash.Add(FStringView(Result.BeforeValue));
	RecorderHash.Add(FStringView(Result.DuringValue));
	RecorderHash.Add(FStringView(Result.AfterValue));
	RecorderHash.Add(FStringView(Result.NextSessionValue));
	RecorderHash.Add(FStringView(Result.AfterLateHotfixValue));
	return Result;
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
