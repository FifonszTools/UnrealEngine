// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "UObject/Package.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.NpcRegister: how a network physics component comes to exist, registers its data, loses its body or its actor, and what flows afterwards. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRegisterSpec, "Flow.NpcRegister", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	bool SetUpWorlds(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunComponentExists(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, UE::NetPhysics::Tests::ENetPhysPawnComponent Component);
	void RunRegisteredEarly(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunRegisteredAfterBeginPlay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunReregistered(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunActorDestroyed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bDuringResims);
	void RunNoWorldNoSolver();
	void RunTransport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunSecondRegistration(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunPhysicsObjectSwapped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunOwnedActorRelaying(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunPredictionOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunWithoutNetAddressableFlag(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	/** The steps of the resimulation a client runs when asked for one of Depth frames on behalf of a body; 0 when it ran none. */
	int32 MeasureResimSteps(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 ClientIndex, int32 Depth);

	/** Drives the pawn from its owner, then forces a resimulation there: checks FirstCheck (inputs reach the server), +1 (inputs reach the observer), +2 (states reach the owner). */
	bool CheckFlowWorks(const FString& CaseId, int32 FirstCheck, UE::NetPhysics::Tests::FNetPhysBodyId Pawn);
	bool CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr int32 NumWorlds = 3;
	/** Measured: seven inputs in flight at the default lag, each refused with one line of each error and of each warning. */
	static constexpr int32 NumRefusedInputs = 7;
	static constexpr int32 NumRefusedInputWarnings = 7;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRegisterSpec)

void FNetPhysFlowNpcRegisterSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);

		Case(TEXT("NRG-03c Input-only registration selects the legacy input transport and no state"), [this, Context]()
		{
			RunTransport(Context, TEXT("NRG-03c"), ENetPhysPawnModel::LegacyInputOnly);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-03d A second registration with other legacy types"), [this, Context]()
		{
			RunSecondRegistration(Context);
		}, ENetPhysHostCapability::Pawn);
	});

	ForEachDriver([this](const FNetPhysCaseContext&)
	{
		Case(TEXT("NRG-12 No world, and a world without a solver"), [this]()
		{
			RunNoWorldNoSolver();
		});
	});
}

void FNetPhysFlowNpcRegisterSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString Suffix = NpcRows::GetIdSuffix(Model);
	const FString ModelName = NpcRows::GetName(Model);

	const FString DefaultSubobjectId = FString::Printf(TEXT("NRG-01%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Component as a default subobject, %s"), *DefaultSubobjectId, *ModelName), [this, Context, DefaultSubobjectId, Model]()
	{
		RunComponentExists(Context, DefaultSubobjectId, Model, ENetPhysPawnComponent::DefaultSubobject);
	}, ENetPhysHostCapability::Pawn);

	const FString RuntimeId = FString::Printf(TEXT("NRG-01b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Component added at runtime, %s"), *RuntimeId, *ModelName), [this, Context, RuntimeId, Model]()
	{
		RunComponentExists(Context, RuntimeId, Model, ENetPhysPawnComponent::AddedAtInitialize);
	}, ENetPhysHostCapability::Pawn);

	const FString EarlyId = FString::Printf(TEXT("NRG-02%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Data registered before the physics thread half exists, %s"), *EarlyId, *ModelName), [this, Context, EarlyId, Model]()
	{
		RunRegisteredEarly(Context, EarlyId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString LateId = FString::Printf(TEXT("NRG-02b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Data registered after BeginPlay, %s"), *LateId, *ModelName), [this, Context, LateId, Model]()
	{
		RunRegisteredAfterBeginPlay(Context, LateId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString TransportId = FString::Printf(TEXT("NRG-03%s"), *Suffix);
	Case(FString::Printf(TEXT("%s The registration selects the transport, %s"), *TransportId, *ModelName), [this, Context, TransportId, Model]()
	{
		RunTransport(Context, TransportId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString SwapId = FString::Printf(TEXT("NRG-05%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Physics object set to another body at runtime, %s"), *SwapId, *ModelName), [this, Context, SwapId, Model]()
	{
		RunPhysicsObjectSwapped(Context, SwapId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString OwnedActorId = FString::Printf(TEXT("NRG-11%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Client-owned actor that is no pawn, relaying local inputs, %s"), *OwnedActorId, *ModelName), [this, Context, OwnedActorId, Model]()
	{
		RunOwnedActorRelaying(Context, OwnedActorId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString UnflaggedId = FString::Printf(TEXT("NRG-13%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Default subobject without the net addressable flag, %s"), *UnflaggedId, *ModelName), [this, Context, UnflaggedId, Model]()
	{
		RunWithoutNetAddressableFlag(Context, UnflaggedId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString PredictionOffId = FString::Printf(TEXT("NRG-13b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Component created while physics prediction is off, %s"), *PredictionOffId, *ModelName), [this, Context, PredictionOffId, Model]()
	{
		RunPredictionOff(Context, PredictionOffId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString ReregisterId = FString::Printf(TEXT("NRG-04%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Unregister and register again, %s"), *ReregisterId, *ModelName), [this, Context, ReregisterId, Model]()
	{
		RunReregistered(Context, ReregisterId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString DestroyId = FString::Printf(TEXT("NRG-07%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Actor destroyed, forward, %s"), *DestroyId, *ModelName), [this, Context, DestroyId, Model]()
	{
		RunActorDestroyed(Context, DestroyId, Model, /*bDuringResims*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString DestroyInResimId = FString::Printf(TEXT("NRG-07b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Actor destroyed while the clients resimulate, %s"), *DestroyInResimId, *ModelName), [this, Context, DestroyInResimId, Model]()
	{
		RunActorDestroyed(Context, DestroyInResimId, Model, /*bDuringResims*/ true);
	}, ENetPhysHostCapability::Pawn);
}

bool FNetPhysFlowNpcRegisterSpec::CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message)
{
	return Check(*FString::Printf(TEXT("%s.%d"), *CaseId, Number), bCondition, Message);
}

bool FNetPhysFlowNpcRegisterSpec::SetUpWorlds(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	return Fixture.SetUp(*this, MakeFixtureOptions(Context)) && Fixture.TickUntilSynced();
}

bool FNetPhysFlowNpcRegisterSpec::CheckFlowWorks(const FString& CaseId, int32 FirstCheck, UE::NetPhysics::Tests::FNetPhysBodyId Pawn)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	IHost& Host = Fixture.GetHost();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 JudgedFrames = 20;
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 40);

	const FNetPhysInputComparison Comparison = CompareLastInputs(Fixture, Pawn, OwnerWorld, JudgedFrames);
	bool bWorks = CheckNumbered(CaseId, FirstCheck, Comparison.NumServerFrames == JudgedFrames && Comparison.NumEqual == JudgedFrames,
		FString::Printf(TEXT("the owner's inputs reach the server: on its last %d frames %s"), JudgedFrames, *DescribeInputs(Comparison)));

	const int32 ObserverApplyInputs = Count(Host.GetPawnCallbackRows(Pawn, ObserverWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward, FromFrame);
	bWorks &= CheckNumbered(CaseId, FirstCheck + 1, ObserverApplyInputs > 0, FString::Printf(TEXT("the owner's inputs reach the observer: it applied %d inputs in forward steps from server frame %d on, expected some"), ObserverApplyInputs, FromFrame));

	/** A client keeps no state of its own without the compare-state flag, so the state its first resimulated step applies is one the server sent. */
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 ResimFromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 6;
	Fixture.RequestResim(Pawn, OwnerClient, 6);
	Fixture.TickPhysicsFrames(10);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	const int32 ResimApplyStates = Count(OwnerRows, ENetPhysPawnCallback::ApplyState, EStep::Resim, ResimFromFrame - 1);
	const int32 ResimApplyInputs = Count(OwnerRows, ENetPhysPawnCallback::ApplyInput, EStep::Resim, ResimFromFrame - 1);
	bWorks &= CheckNumbered(CaseId, FirstCheck + 2, NumResims >= 1 && ResimApplyStates >= 1 && ResimApplyInputs >= 1,
		FString::Printf(TEXT("the server's states reach the owner: %d resimulations ran there, with %d states and %d inputs applied in their steps, expected at least one of each"), NumResims, ResimApplyStates, ResimApplyInputs));

	AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(ObserverApplyInputs > 0 ? 1 : 0);
	RecorderHash.Add(ResimApplyStates);
	RecorderHash.Add(ResimApplyInputs);
	return bWorks;
}

void FNetPhysFlowNpcRegisterSpec::RunComponentExists(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, UE::NetPhysics::Tests::ENetPhysPawnComponent Component)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	if (!SetUpWorlds(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	Fixture.TickPhysicsFrames(5);

	FNetPhysPawnParams Params;
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.Component = Component;
	/** With these flags every machine builds a state on every step, so the first callback of the component shows on the clients as well. */
	Params.bSetCompareFlags = true;
	Params.bCompareState = true;
	Params.bCompareStateIncludeSimProxies = true;
	const int32 SpawnFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);

	const FNetPhysPawnStatus ServerStatus = Host.GetPawnStatus(Pawn, FNetPhysFixture::ServerWorldIndex);
	CheckNumbered(CaseId, 1, ServerStatus.bHasComponent && ServerStatus.bHasPhysicsThreadHalf,
		FString::Printf(TEXT("server, right after the spawn: the pawn has a network physics component (%d) with a physics thread half (%d)"), ServerStatus.bHasComponent ? 1 : 0, ServerStatus.bHasPhysicsThreadHalf ? 1 : 0));
	if (!WaitForPawn(*this, Pawn, /*bHasOwner*/ true))
	{
		return;
	}
	const FNetPhysPawnStatus OwnerStatus = Host.GetPawnStatus(Pawn, FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	const FNetPhysPawnStatus ObserverStatus = Host.GetPawnStatus(Pawn, FNetPhysFixture::GetClientWorldIndex(ObserverClient));
	CheckNumbered(CaseId, 2, OwnerStatus.bHasComponent && OwnerStatus.bHasPhysicsThreadHalf && ObserverStatus.bHasComponent && ObserverStatus.bHasPhysicsThreadHalf,
		FString::Printf(TEXT("clients: the pawn has a network physics component with a physics thread half on the owner (%d, %d) and on the observer (%d, %d)"),
			OwnerStatus.bHasComponent ? 1 : 0, OwnerStatus.bHasPhysicsThreadHalf ? 1 : 0, ObserverStatus.bHasComponent ? 1 : 0, ObserverStatus.bHasPhysicsThreadHalf ? 1 : 0));

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 40);

	/** The drive's own sim callback is created in the same call as the component: its first step is the first step after the creation. */
	int32 NumWorldsStartingLate = 0;
	FString Starts;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Pawn, WorldIndex);
		const int32 FirstSimulate = GetFirstFrame(Rows, ENetPhysPawnCallback::Simulate, EStep::Forward);
		const int32 FirstState = GetFirstFrame(Rows, ENetPhysPawnCallback::BuildState, EStep::Forward);
		NumWorldsStartingLate += (FirstSimulate == INDEX_NONE || FirstState != FirstSimulate) ? 1 : 0;
		Starts += FString::Printf(TEXT(" world %d: drive %d, component %d;"), WorldIndex, FirstSimulate - SpawnFrame, FirstState - SpawnFrame);
		RecorderHash.Add(FirstState - FirstSimulate);
	}
	const int32 ServerFirstState = GetFirstFrame(Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::ServerWorldIndex), ENetPhysPawnCallback::BuildState, EStep::Forward);
	LogValue(TEXT("ServerFirstCallbackAfterSpawn"), ServerFirstState - SpawnFrame);
	CheckNumbered(CaseId, 3, NumWorldsStartingLate == 0 && ServerFirstState == SpawnFrame,
		FString::Printf(TEXT("the component's callbacks start on the first step after it was created: first step of the drive and first callback of the component, in server frames after the spawn:%s expected the same step in every world, and 0 on the server"), *Starts));

	const FNetPhysInputComparison Comparison = CompareLastInputs(Fixture, Pawn, OwnerWorld, 20);
	CheckNumbered(CaseId, 4, Comparison.NumServerFrames == 20 && Comparison.NumEqual == 20, FString::Printf(TEXT("the owner's inputs reach the server: on its last 20 frames %s"), *DescribeInputs(Comparison)));

	const int32 ObserverApplyInputs = Count(Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::GetClientWorldIndex(ObserverClient)), ENetPhysPawnCallback::ApplyInput, EStep::Forward);
	CheckNumbered(CaseId, 5, ObserverApplyInputs > 0, FString::Printf(TEXT("the owner's inputs reach the observer: it applied %d inputs in forward steps, expected some"), ObserverApplyInputs));

	AddToHash(RecorderHash, Comparison);
	AddToHash(RecorderHash, Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::ServerWorldIndex), SpawnFrame);
}

void FNetPhysFlowNpcRegisterSpec::RunRegisteredEarly(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWorlds(Context))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.Registration = ENetPhysDriveRegistration::AtRegister;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	CheckFlowWorks(CaseId, 1, Pawn);
}

void FNetPhysFlowNpcRegisterSpec::RunRegisteredAfterBeginPlay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWorlds(Context))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Registration = ENetPhysDriveRegistration::None;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Fixture.TickPhysicsFrames(10);

	/** Every machine registers in the same engine frame, long after its component began play. */
	const ENetPhysPawnOperation Register = Model == ENetPhysPawnModel::Payload ? ENetPhysPawnOperation::RegisterPayloadData : ENetPhysPawnOperation::RegisterLegacyData;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Host.ApplyPawnOperation(Pawn, WorldIndex, Register);
	}
	Fixture.TickPhysicsFrames(10);

	int32 NumWorldsWithHistories = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysPawnStatus Status = Host.GetPawnStatus(Pawn, WorldIndex);
		NumWorldsWithHistories += (Status.bHasInputHistory && Status.bHasStateHistory) ? 1 : 0;
	}
	LogValue(TEXT("WorldsWithHistories"), NumWorldsWithHistories);
	CheckNumbered(CaseId, 1, NumWorldsWithHistories == NumWorlds, FString::Printf(TEXT("%d of %d worlds have an input and a state history on the physics thread after the late registration"), NumWorldsWithHistories, NumWorlds));
	CheckFlowWorks(CaseId, 2, Pawn);
}

void FNetPhysFlowNpcRegisterSpec::RunReregistered(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWorlds(Context))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	NpcRows::TickWithChangingInput(Fixture, Pawn, FNetPhysFixture::GetClientWorldIndex(OwnerClient), 20);

	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Host.ApplyPawnOperation(Pawn, WorldIndex, ENetPhysPawnOperation::ReregisterComponent);
	}
	Fixture.TickPhysicsFrames(10);

	int32 NumWorldsWithHalf = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		NumWorldsWithHalf += Host.GetPawnStatus(Pawn, WorldIndex).bHasPhysicsThreadHalf ? 1 : 0;
	}
	LogValue(TEXT("WorldsWithPhysicsThreadHalf"), NumWorldsWithHalf);
	CheckNumbered(CaseId, 1, NumWorldsWithHalf == NumWorlds, FString::Printf(TEXT("%d of %d worlds have a physics thread half again after the component was unregistered and registered"), NumWorldsWithHalf, NumWorlds));
	CheckFlowWorks(CaseId, 2, Pawn);
}

void FNetPhysFlowNpcRegisterSpec::RunActorDestroyed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bDuringResims)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWorlds(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	/** A body of its own to resimulate on behalf of: the pawn's is gone when the resimulations matter. */
	FNetPhysBodyParams TriggerParams;
	TriggerParams.Location = FVector(0.0, 600.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Trigger = Host.SpawnBody(TriggerParams);

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	NpcRows::TickWithChangingInput(Fixture, Pawn, FNetPhysFixture::GetClientWorldIndex(OwnerClient), 40);

	/** Read while the pawn lives, so the host keeps its callback logs past it. */
	int32 NumWorldsWithRows = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		NumWorldsWithRows += Host.GetPawnStatus(Pawn, WorldIndex).NumCallbackRows > 0 ? 1 : 0;
	}
	if (!Check(TEXT("Setup.Rows"), NumWorldsWithRows == NumWorlds, FString::Printf(TEXT("the pawn logged callbacks in %d of %d worlds before it is destroyed"), NumWorldsWithRows, NumWorlds)))
	{
		return;
	}

	/** The owner's inputs for the frames it leads the server by are still on their way: the server refuses each one for an object it no longer has, with two errors and two warnings. */
	AddExpectedMessagePlain(TEXT("Object resolution FAILED"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, NumRefusedInputWarnings);
	AddExpectedMessagePlain(TEXT("FAILED (GetFunctionAndObject)"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, NumRefusedInputWarnings);
	AddExpectedMessagePlain(TEXT("Skipping RPC due missing object or function"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, NumRefusedInputs);
	AddExpectedMessagePlain(TEXT("Rejected RPC"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, NumRefusedInputs);
	Host.DestroyBody(Pawn);
	int32 GoneEngineFrame[NumWorlds] = { 0, INDEX_NONE, INDEX_NONE };
	int32 RowsWhenGone[NumWorlds] = { Host.GetPawnStatus(Pawn, FNetPhysFixture::ServerWorldIndex).NumCallbackRows, 0, 0 };
	int32 ResimsInGoneFrame[NumWorlds] = { 0, 0, 0 };
	const int32 NumFramesWatched = 40;
	for (int32 Frame = 0; Frame < NumFramesWatched; ++Frame)
	{
		int32 ResimsBefore[NumWorlds] = { 0, 0, 0 };
		for (int32 WorldIndex = 1; WorldIndex < NumWorlds; ++WorldIndex)
		{
			ResimsBefore[WorldIndex] = Fixture.GetRecorder().NumResims(WorldIndex);
			if (bDuringResims && Frame < 24)
			{
				Fixture.RequestResim(Trigger, WorldIndex - 1, 4);
			}
		}
		Fixture.TickFrames(1);
		for (int32 WorldIndex = 1; WorldIndex < NumWorlds; ++WorldIndex)
		{
			if (GoneEngineFrame[WorldIndex] == INDEX_NONE && !Host.DoesBodyExist(Pawn, WorldIndex))
			{
				GoneEngineFrame[WorldIndex] = Frame;
				RowsWhenGone[WorldIndex] = Host.GetPawnStatus(Pawn, WorldIndex).NumCallbackRows;
				ResimsInGoneFrame[WorldIndex] = Fixture.GetRecorder().NumResims(WorldIndex) - ResimsBefore[WorldIndex];
			}
		}
	}

	int32 NumWorldsGone = 0;
	int32 NumCallbacksAfterShutdown = 0;
	int32 NumRowsAfterGone = 0;
	int32 NumClientsResimulatingWhenGone = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysPawnStatus Status = Host.GetPawnStatus(Pawn, WorldIndex);
		NumWorldsGone += GoneEngineFrame[WorldIndex] != INDEX_NONE ? 1 : 0;
		NumCallbacksAfterShutdown += Status.NumCallbacksAfterShutdown;
		NumRowsAfterGone += Status.NumCallbackRows - RowsWhenGone[WorldIndex];
		NumClientsResimulatingWhenGone += (WorldIndex > 0 && ResimsInGoneFrame[WorldIndex] > 0) ? 1 : 0;
		LogValue(*FString::Printf(TEXT("CallbacksAfterShutdownWorld%d"), WorldIndex), Status.NumCallbacksAfterShutdown);
		RecorderHash.Add(GoneEngineFrame[WorldIndex]);
		RecorderHash.Add(Status.NumCallbacksAfterShutdown);
	}
	LogValue(TEXT("OwnerGoneAfterEngineFrames"), GoneEngineFrame[1]);
	LogValue(TEXT("ObserverGoneAfterEngineFrames"), GoneEngineFrame[2]);
	if (!Check(TEXT("Setup.Gone"), NumWorldsGone == NumWorlds, FString::Printf(TEXT("the pawn is gone from %d of %d worlds %d engine frames after the server destroyed it"), NumWorldsGone, NumWorlds, NumFramesWatched)))
	{
		return;
	}
	if (bDuringResims)
	{
		Check(TEXT("Setup.Resims"), NumClientsResimulatingWhenGone == NumWorlds - 1, FString::Printf(TEXT("%d of %d clients ran a resimulation in the engine frame the pawn left them"), NumClientsResimulatingWhenGone, NumWorlds - 1));
	}
	CheckNumbered(CaseId, 1, NumCallbacksAfterShutdown == 0, FString::Printf(TEXT("%d callbacks reached the pawn's consumer after it shut down, over all worlds, expected none"), NumCallbacksAfterShutdown));
	CheckNumbered(CaseId, 2, NumRowsAfterGone == 0, FString::Printf(TEXT("%d callback rows were logged after the engine frame in which the pawn left each world, expected none"), NumRowsAfterGone));
}

int32 FNetPhysFlowNpcRegisterSpec::MeasureResimSteps(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 ClientIndex, int32 Depth)
{
	using namespace UE::NetPhysics::Tests;

	const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	const int32 NumBefore = Fixture.GetRecorder().NumResims(WorldIndex);
	Fixture.RequestResim(Body, ClientIndex, Depth);
	Fixture.TickPhysicsFrames(4);
	return Fixture.GetRecorder().NumResims(WorldIndex) > NumBefore ? Fixture.GetRecorder().GetResim(WorldIndex, NumBefore).NumSteps : 0;
}

void FNetPhysFlowNpcRegisterSpec::RunTransport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	if (!SetUpWorlds(Context))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 40);
	const FNetPhysInputComparison Comparison = CompareLastInputs(Fixture, Pawn, OwnerWorld, 20);
	Fixture.RequestResim(Pawn, OwnerClient, 6);
	Fixture.TickPhysicsFrames(10);

	const bool bPayload = Model == ENetPhysPawnModel::Payload;
	const bool bHasState = Model != ENetPhysPawnModel::LegacyInputOnly;
	const FNetPhysPawnStatus OwnerStatus = Host.GetPawnStatus(Pawn, OwnerWorld);
	const FNetPhysPawnStatus ObserverStatus = Host.GetPawnStatus(Pawn, ObserverWorld);

	/** States go to every client, in the proxy property of the legacy model or in the collection property of the payload model. */
	const bool bLegacyStatesExpected = bHasState && !bPayload;
	const bool bStateCollectionExpected = bHasState && bPayload;
	CheckNumbered(CaseId, 1, OwnerStatus.bHoldsLegacyStates == bLegacyStatesExpected && ObserverStatus.bHoldsLegacyStates == bLegacyStatesExpected
			&& (OwnerStatus.NumStateCollectionElements > 0) == bStateCollectionExpected && (ObserverStatus.NumStateCollectionElements > 0) == bStateCollectionExpected,
		FString::Printf(TEXT("states on the clients: legacy proxy holds data on the owner %d and on the observer %d, expected %d; state collection elements on the owner %d and on the observer %d, expected %s"),
			OwnerStatus.bHoldsLegacyStates ? 1 : 0, ObserverStatus.bHoldsLegacyStates ? 1 : 0, bLegacyStatesExpected ? 1 : 0, OwnerStatus.NumStateCollectionElements, ObserverStatus.NumStateCollectionElements, bStateCollectionExpected ? TEXT("some") : TEXT("none")));

	/** The owner's inputs go to the clients that do not own the pawn. */
	CheckNumbered(CaseId, 2, ObserverStatus.bHoldsLegacyRemoteInputs == !bPayload && (ObserverStatus.NumRemoteInputCollectionElements > 0) == bPayload,
		FString::Printf(TEXT("remote inputs on the observer: legacy proxy holds data %d, expected %d; remote input collection elements %d, expected %s"),
			ObserverStatus.bHoldsLegacyRemoteInputs ? 1 : 0, bPayload ? 0 : 1, ObserverStatus.NumRemoteInputCollectionElements, bPayload ? TEXT("some") : TEXT("none")));

	int32 NumWorldsWithInputHistory = 0;
	int32 NumWorldsWithStateHistory = 0;
	int32 NumStateRows = 0;
	int32 NumDataRows = 0;
	int32 NumPayloadRows = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysPawnStatus Status = Host.GetPawnStatus(Pawn, WorldIndex);
		NumWorldsWithInputHistory += Status.bHasInputHistory ? 1 : 0;
		NumWorldsWithStateHistory += Status.bHasStateHistory ? 1 : 0;
		const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Pawn, WorldIndex);
		NumStateRows += Count(Rows, ENetPhysPawnCallback::BuildState, EStep::Any) + Count(Rows, ENetPhysPawnCallback::ApplyState, EStep::Any);
		int32 NumWorldDataRows = 0;
		int32 NumWorldPayloadRows = 0;
		CountDataRows(Rows, NumWorldDataRows, NumWorldPayloadRows);
		NumDataRows += NumWorldDataRows;
		NumPayloadRows += NumWorldPayloadRows;
	}
	CheckNumbered(CaseId, 3, NumWorldsWithInputHistory == NumWorlds && NumWorldsWithStateHistory == (bHasState ? NumWorlds : 0) && (NumStateRows > 0) == bHasState,
		FString::Printf(TEXT("histories on the physics thread: an input history in %d of %d worlds, a state history in %d, expected %d; %d state callbacks over all worlds, expected %s"),
			NumWorldsWithInputHistory, NumWorlds, NumWorldsWithStateHistory, bHasState ? NumWorlds : 0, NumStateRows, bHasState ? TEXT("some") : TEXT("none")));
	CheckNumbered(CaseId, 4, NumDataRows > 0 && NumPayloadRows == (bPayload ? NumDataRows : 0),
		FString::Printf(TEXT("consumer: %d of %d callbacks with data came through the payload model's interface, expected %s"), NumPayloadRows, NumDataRows, bPayload ? TEXT("all") : TEXT("none")));

	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const int32 ObserverApplyInputs = Count(Host.GetPawnCallbackRows(Pawn, ObserverWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward);
	const int32 OwnerResimApplyInputs = Count(OwnerRows, ENetPhysPawnCallback::ApplyInput, EStep::Resim);
	const int32 OwnerResimApplyStates = Count(OwnerRows, ENetPhysPawnCallback::ApplyState, EStep::Resim);
	CheckNumbered(CaseId, 5, Comparison.NumServerFrames == 20 && Comparison.NumEqual == 20 && ObserverApplyInputs > 0 && OwnerResimApplyInputs > 0 && (OwnerResimApplyStates > 0) == bHasState,
		FString::Printf(TEXT("flow: on the server's last 20 frames %s; the observer applied %d inputs, expected some; the owner's forced resimulation applied %d inputs, expected some, and %d states, expected %s"),
			*DescribeInputs(Comparison), ObserverApplyInputs, OwnerResimApplyInputs, OwnerResimApplyStates, bHasState ? TEXT("some") : TEXT("none")));

	AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(NumWorldsWithStateHistory);
	RecorderHash.Add(NumPayloadRows > 0 ? 1 : 0);
	RecorderHash.Add(OwnerResimApplyStates);
}

void FNetPhysFlowNpcRegisterSpec::RunSecondRegistration(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWorlds(Context))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	NpcRows::TickWithChangingInput(Fixture, Pawn, FNetPhysFixture::GetClientWorldIndex(OwnerClient), 30);

	uint64 HistoryBefore[NumWorlds] = { 0, 0, 0 };
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		HistoryBefore[WorldIndex] = Host.GetPawnStatus(Pawn, WorldIndex).InputHistoryId;
		Host.ApplyPawnOperation(Pawn, WorldIndex, ENetPhysPawnOperation::RegisterOtherLegacyData);
	}
	Fixture.TickPhysicsFrames(10);

	int32 NumWorldsWithNewHistory = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysPawnStatus Status = Host.GetPawnStatus(Pawn, WorldIndex);
		NumWorldsWithNewHistory += (HistoryBefore[WorldIndex] != 0 && Status.InputHistoryId != 0 && Status.InputHistoryId != HistoryBefore[WorldIndex] && Status.bHasStateHistory) ? 1 : 0;
	}
	Check(TEXT("NRG-03d.1"), NumWorldsWithNewHistory == NumWorlds, FString::Printf(TEXT("%d of %d worlds hold another input history on the physics thread after the second registration than before it"), NumWorldsWithNewHistory, NumWorlds));
	CheckFlowWorks(TEXT("NRG-03d"), 2, Pawn);
	RecorderHash.Add(NumWorldsWithNewHistory);
}

void FNetPhysFlowNpcRegisterSpec::RunPhysicsObjectSwapped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWorlds(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams OtherParams;
	OtherParams.Location = FVector(0.0, 600.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Other = Host.SpawnBody(OtherParams);

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	NpcRows::TickWithChangingInput(Fixture, Pawn, FNetPhysFixture::GetClientWorldIndex(OwnerClient), 30);

	/** Not judged: how deep the observer resimulates for a request of 3 frames, on behalf of the pawn's body and of the other one, before and after the swap. */
	LogValue(TEXT("ObserverResimStepsForPawnBefore"), MeasureResimSteps(Pawn, ObserverClient, 3));
	LogValue(TEXT("ObserverResimStepsForOtherBefore"), MeasureResimSteps(Other, ObserverClient, 3));

	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Host.SetPawnPhysicsObject(Pawn, WorldIndex, Other);
	}
	Fixture.TickPhysicsFrames(10);
	CheckFlowWorks(CaseId, 1, Pawn);

	LogValue(TEXT("ObserverResimStepsForPawnAfter"), MeasureResimSteps(Pawn, ObserverClient, 3));
	LogValue(TEXT("ObserverResimStepsForOtherAfter"), MeasureResimSteps(Other, ObserverClient, 3));
}

void FNetPhysFlowNpcRegisterSpec::RunOwnedActorRelaying(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	if (!SetUpWorlds(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams Params;
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bIsPawn = false;
	const FNetPhysBodyId Actor = Host.SpawnPawn(Params);
	if (!WaitForPawn(*this, Actor, /*bHasOwner*/ false))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	Fixture.TickPhysicsFrames(10);
	/** Not judged: an actor owned by the local player controller resolves that controller, so the component can be locally controlled before it relays. */
	LogValue(TEXT("OwnerLocallyControlledBeforeRelaying"), Host.GetPawnStatus(Actor, OwnerWorld).bIsLocallyControlled ? 1.0 : 0.0);

	Host.ApplyPawnOperation(Actor, OwnerWorld, ENetPhysPawnOperation::StartRelayingLocalInputs);
	TickWithChangingInput(Fixture, Actor, OwnerWorld, 40);

	const int32 ToFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 1;
	const FNetPhysPawnStatus OwnerStatus = Host.GetPawnStatus(Actor, OwnerWorld);
	const FNetPhysPawnStatus ServerStatus = Host.GetPawnStatus(Actor, FNetPhysFixture::ServerWorldIndex);
	const FNetPhysPawnStatus ObserverStatus = Host.GetPawnStatus(Actor, ObserverWorld);
	const int32 OwnerFramesWithoutOneInput = CountFramesWithoutExactlyOne(Host.GetPawnCallbackRows(Actor, OwnerWorld), ENetPhysPawnCallback::BuildInput, ToFrame - 19, ToFrame);
	CheckNumbered(CaseId, 1, OwnerStatus.bIsRelayingLocalInputs && OwnerStatus.bIsLocallyControlled && OwnerStatus.bPhysicsThreadIsLocallyControlled && OwnerFramesWithoutOneInput == 0
			&& !ServerStatus.bIsLocallyControlled && !ObserverStatus.bIsLocallyControlled,
		FString::Printf(TEXT("the owning client acts as owner: relaying %d, locally controlled on the game thread %d and on the physics thread %d, %d of its last 20 frames without exactly one built input; locally controlled on the server %d and on the observer %d, expected neither"),
			OwnerStatus.bIsRelayingLocalInputs ? 1 : 0, OwnerStatus.bIsLocallyControlled ? 1 : 0, OwnerStatus.bPhysicsThreadIsLocallyControlled ? 1 : 0, OwnerFramesWithoutOneInput, ServerStatus.bIsLocallyControlled ? 1 : 0, ObserverStatus.bIsLocallyControlled ? 1 : 0));

	const FNetPhysInputComparison Comparison = CompareLastInputs(Fixture, Actor, OwnerWorld, 20);
	CheckNumbered(CaseId, 2, Comparison.NumServerFrames == 20 && Comparison.NumEqual == 20 && Comparison.NumNotReceived == 0,
		FString::Printf(TEXT("the owning client's inputs reach the server: on its last 20 frames %s"), *DescribeInputs(Comparison)));

	const int32 ObserverApplyInputs = Count(Host.GetPawnCallbackRows(Actor, ObserverWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward, ToFrame - 19, ToFrame);
	CheckNumbered(CaseId, 3, ObserverApplyInputs > 0, FString::Printf(TEXT("the observer applied %d inputs in forward steps on the last 20 frames, expected some"), ObserverApplyInputs));

	AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(OwnerFramesWithoutOneInput);
}

void FNetPhysFlowNpcRegisterSpec::RunWithoutNetAddressableFlag(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWorlds(Context))
	{
		return;
	}
	/** A default subobject has a stable name for the network without the flag, so the component replicates all the same: the code decides, against the catalog row. */
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bSetNetAddressable = false;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	CheckFlowWorks(CaseId, 1, Pawn);
}

void FNetPhysFlowNpcRegisterSpec::RunPredictionOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsPrediction = false;
	/** What the designer gets to see: one warning from each machine's component when its physics thread half sets up. */
	AddExpectedMessagePlain(TEXT("A NetworkPhysicsComponent is trying to set up but"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, NumWorlds);
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams Params;
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	if (!Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned the pawn")) || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	TickWithChangingInput(Fixture, Pawn, FNetPhysFixture::GetClientWorldIndex(OwnerClient), 60);

	int32 NumWorldsWithHalf = 0;
	int32 NumDataRows = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		NumWorldsWithHalf += Host.GetPawnStatus(Pawn, WorldIndex).bHasPhysicsThreadHalf ? 1 : 0;
		int32 NumWorldDataRows = 0;
		int32 NumWorldPayloadRows = 0;
		CountDataRows(Host.GetPawnCallbackRows(Pawn, WorldIndex), NumWorldDataRows, NumWorldPayloadRows);
		NumDataRows += NumWorldDataRows;
	}
	LogValue(TEXT("WorldsWithPhysicsThreadHalf"), NumWorldsWithHalf);
	CheckNumbered(CaseId, 1, NumDataRows == 0, FString::Printf(TEXT("with physics prediction off the component called its consumer %d times with data over all worlds in 60 frames, expected none: nothing is built, sent or applied"), NumDataRows));
	RecorderHash.Add(NumDataRows);
	RecorderHash.Add(NumWorldsWithHalf);
}

void FNetPhysFlowNpcRegisterSpec::RunNoWorldNoSolver()
{
	using namespace UE::NetPhysics::Tests;

	/** HasServerWorld and TickComponent are left out without a world: they read the world without a test, which would stop the editor, not fail the case. */
	UNetworkPhysicsComponent* Loose = NewObject<UNetworkPhysicsComponent>(GetTransientPackage());
	UNetPhysTestDriveComponent::RegisterDataWithoutConsumer(*Loose, ENetPhysPawnModel::Legacy);
	UNetPhysTestDriveComponent::RegisterDataWithoutConsumer(*Loose, ENetPhysPawnModel::Payload);
	Loose->SetActionHandler(nullptr);
	Loose->SetPhysicsObject(nullptr);
	Loose->RemoveDataHistory();
	Loose->AddDataHistory();
	Loose->SetCompareStateToTriggerRewind(true, true);
	Loose->SetCompareInputToTriggerRewind(true);
	Loose->EnqueueImmediateActionInstance_External(TInstancedStruct<FNetworkPhysicsActionPayload>::Make<FNetworkPhysicsActionPayload>(), 1u);
	Loose->StopRelayingLocalInputsDeferred();
	const bool bLooseIsInert = Loose->GetNetworkPhysicsComponent_Internal() == nullptr && !Loose->GetInputHistory_Internal().IsValid() && !Loose->GetStateHistory_Internal().IsValid()
		&& !Loose->IsLocallyControlled() && !Loose->IsNetworkPhysicsTickOffsetAssigned() && !Loose->GetIsRelayingLocalInputs();
	Check(TEXT("NRG-12.1"), bLooseIsInert, TEXT("a component without a world took every registration and setter call, and has no physics thread half, no history, no local control and no tick offset"));

	/** A game world made without a physics scene has no solver for the component to create its physics thread half on. */
	UWorld::InitializationValues WorldValues;
	WorldValues.CreatePhysicsScene(false);
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld*/ false, FName(TEXT("NetPhysNoSolverWorld")), nullptr, /*bAddToRoot*/ true, SP_NumPlatforms, &WorldValues);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	AActor* Actor = World->SpawnActor<AActor>();
	UNetworkPhysicsComponent* Registered = NewObject<UNetworkPhysicsComponent>(Actor);
	Registered->RegisterComponent();
	if (!Registered->HasBeenInitialized())
	{
		Registered->InitializeComponent();
	}
	UNetPhysTestDriveComponent::RegisterDataWithoutConsumer(*Registered, ENetPhysPawnModel::Legacy);
	UNetPhysTestDriveComponent::RegisterDataWithoutConsumer(*Registered, ENetPhysPawnModel::Payload);
	Registered->SetActionHandler(nullptr);
	Registered->RemoveDataHistory();
	Registered->AddDataHistory();
	Registered->SetCompareStateToTriggerRewind(true, true);
	Registered->SetCompareInputToTriggerRewind(true);
	Registered->EnqueueImmediateActionInstance_External(TInstancedStruct<FNetworkPhysicsActionPayload>::Make<FNetworkPhysicsActionPayload>(), 1u);
	Registered->TickComponent(1.0f / 30.0f, LEVELTICK_All, nullptr);
	const bool bHasScene = World->GetPhysicsScene() != nullptr;
	const bool bRegisteredIsInert = Registered->IsRegistered() && Registered->HasBeenInitialized() && Registered->GetNetworkPhysicsComponent_Internal() == nullptr
		&& !Registered->GetInputHistory_Internal().IsValid() && !Registered->GetStateHistory_Internal().IsValid() && !Registered->HasServerWorld() && !Registered->IsLocallyControlled();
	Check(TEXT("NRG-12.2"), !bHasScene && bRegisteredIsInert,
		FString::Printf(TEXT("a component registered and initialized in a world without a physics scene (scene %d) took every call and one tick, and has no physics thread half and no history"), bHasScene ? 1 : 0));
	RecorderHash.Add(bLooseIsInert ? 1 : 0);
	RecorderHash.Add(bRegisteredIsInert ? 1 : 0);

	World->DestroyWorld(/*bInformEngineOfWorld*/ false);
	GEngine->DestroyWorldContext(World);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
