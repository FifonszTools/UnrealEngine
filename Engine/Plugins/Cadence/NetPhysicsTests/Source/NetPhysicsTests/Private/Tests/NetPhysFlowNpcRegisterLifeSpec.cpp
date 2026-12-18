// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/AutomationTest.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.NpcRegister, the life of the registration: the body a network physics component is registered on goes away, and its histories are taken out of the rewind data and put back in one frame. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRegisterLifeSpec, "Flow.NpcRegister", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	void RunBodyDestroyed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunRemoveAndAddInOneFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	/** Loses what the observer receives in one tick and asks it for a resimulation from the oldest frame its state history then lacks, on behalf of the pawn's body: returns how many frames before that frame the resimulation started, INDEX_NONE when no state was lost or no resimulation ran. */
	int32 MeasureResimStartAtLostState(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, const TCHAR* When);
	bool CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr int32 NumWorlds = 3;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRegisterLifeSpec)

void FNetPhysFlowNpcRegisterLifeSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);
	});
}

void FNetPhysFlowNpcRegisterLifeSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString Suffix = NpcRows::GetIdSuffix(Model);
	const FString ModelName = NpcRows::GetName(Model);

	const FString DestroyedId = FString::Printf(TEXT("NRG-06%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Body destroyed while the component lives, %s"), *DestroyedId, *ModelName), [this, Context, DestroyedId, Model]()
	{
		RunBodyDestroyed(Context, DestroyedId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString OneFrameId = FString::Printf(TEXT("NRG-06b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s.ByBehaviour Histories removed and added in one frame, %s"), *OneFrameId, *ModelName), [this, Context, OneFrameId, Model]()
	{
		RunRemoveAndAddInOneFrame(Context, OneFrameId, Model);
	}, ENetPhysHostCapability::Pawn);
}

bool FNetPhysFlowNpcRegisterLifeSpec::CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message)
{
	return Check(*FString::Printf(TEXT("%s.%d"), *CaseId, Number), bCondition, Message);
}

void FNetPhysFlowNpcRegisterLifeSpec::RunBodyDestroyed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)) || !Fixture.TickUntilSynced())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	/** The body the component is pointed at and that then goes, and one to resimulate on behalf of while it goes. */
	FNetPhysBodyParams OtherParams;
	OtherParams.Location = FVector(0.0, 600.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Other = Host.SpawnBody(OtherParams);
	FNetPhysBodyParams TriggerParams;
	TriggerParams.Location = FVector(0.0, -600.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Trigger = Host.SpawnBody(TriggerParams);

	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	const FNetPhysBodyId Pawn = SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 30);

	/** The pawn's own body stays: its drive pushes it. The component's histories and requests go to the other body. */
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		Host.SetPawnPhysicsObject(Pawn, WorldIndex, Other);
	}
	TickWithChangingInput(Fixture, Pawn, OwnerWorld, 10);

	const int32 DestroyFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Fixture.GetRecorder().NumResims(ObserverWorld);
	Host.DestroyBody(Other);
	const int32 NumFramesWatched = 60;
	const int32 NumFramesWithResims = 30;
	int32 GoneEngineFrame[NumWorlds] = { 0, INDEX_NONE, INDEX_NONE };
	int32 ResimsWhenGone[NumWorlds] = { 0, 0, 0 };
	for (int32 Frame = 0; Frame < NumFramesWatched; ++Frame)
	{
		int32 ResimsBefore[NumWorlds] = { 0, 0, 0 };
		for (int32 WorldIndex = 1; WorldIndex < NumWorlds; ++WorldIndex)
		{
			ResimsBefore[WorldIndex] = Fixture.GetRecorder().NumResims(WorldIndex);
			if (Frame < NumFramesWithResims)
			{
				Fixture.RequestResim(Trigger, WorldIndex - 1, 4);
			}
		}
		TickWithChangingInput(Fixture, Pawn, OwnerWorld, 1);
		for (int32 WorldIndex = 1; WorldIndex < NumWorlds; ++WorldIndex)
		{
			if (GoneEngineFrame[WorldIndex] == INDEX_NONE && !Host.DoesBodyExist(Other, WorldIndex))
			{
				GoneEngineFrame[WorldIndex] = Frame;
				ResimsWhenGone[WorldIndex] = Fixture.GetRecorder().NumResims(WorldIndex) - ResimsBefore[WorldIndex];
			}
		}
	}
	const int32 NumOwnerResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Fixture.GetRecorder().NumResims(ObserverWorld) - NumObserverResimsBefore;
	LogValue(TEXT("OwnerGoneAfterEngineFrames"), GoneEngineFrame[1]);
	LogValue(TEXT("ObserverGoneAfterEngineFrames"), GoneEngineFrame[2]);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	const bool bGoneEverywhere = !Host.DoesBodyExist(Other, FNetPhysFixture::ServerWorldIndex) && GoneEngineFrame[1] != INDEX_NONE && GoneEngineFrame[2] != INDEX_NONE;
	if (!Check(TEXT("Setup.Gone"), bGoneEverywhere && ResimsWhenGone[1] > 0 && ResimsWhenGone[2] > 0,
		FString::Printf(TEXT("the body the component was pointed at left the owner after %d engine frames and the observer after %d, and each ran a resimulation in the frame it left (%d and %d)"), GoneEngineFrame[1], GoneEngineFrame[2], ResimsWhenGone[1], ResimsWhenGone[2])))
	{
		return;
	}

	/** A callback into the freed particle would stop the editor or log an ensure, which fails the case; what is judged here is that the component goes on as if nothing happened. */
	int32 NumWorldsWithComponent = 0;
	int32 NumCallbacksAfterShutdown = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysPawnStatus Status = Host.GetPawnStatus(Pawn, WorldIndex);
		NumWorldsWithComponent += (Status.bExists && Status.bHasComponent && Status.bHasPhysicsThreadHalf) ? 1 : 0;
		NumCallbacksAfterShutdown += Status.NumCallbacksAfterShutdown;
	}
	CheckNumbered(CaseId, 1, NumWorldsWithComponent == NumWorlds && NumCallbacksAfterShutdown == 0,
		FString::Printf(TEXT("after its body was destroyed the component lives with its physics thread half in %d of %d worlds, and %d callbacks reached a consumer that had shut down (none expected)"), NumWorldsWithComponent, NumWorlds, NumCallbacksAfterShutdown));

	const int32 JudgedFrames = 20;
	const FNetPhysInputComparison Comparison = CompareLastInputs(Fixture, Pawn, OwnerWorld, JudgedFrames);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 1;
	const int32 ObserverApplyInputs = Count(Host.GetPawnCallbackRows(Pawn, ObserverWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward, ToFrame - JudgedFrames + 1, ToFrame);
	CheckNumbered(CaseId, 2, Comparison.NumServerFrames == JudgedFrames && Comparison.NumEqual == JudgedFrames && ObserverApplyInputs > 0,
		FString::Printf(TEXT("the flow goes on: on the server's last %d frames %s; the observer applied %d inputs on them, expected some"), JudgedFrames, *DescribeInputs(Comparison), ObserverApplyInputs));

	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const int32 OwnerResimInputsAfter = Count(OwnerRows, ENetPhysPawnCallback::ApplyInput, EStep::Resim, DestroyFrame);
	CheckNumbered(CaseId, 3, NumOwnerResims >= NumFramesWithResims / 2 && NumObserverResims >= NumFramesWithResims / 2 && OwnerResimInputsAfter > 0,
		FString::Printf(TEXT("the clients went on resimulating across the destruction (owner %d times, observer %d, at least %d each expected) and the owner's component applied %d inputs in resimulated steps from the destruction on, expected some"), NumOwnerResims, NumObserverResims, NumFramesWithResims / 2, OwnerResimInputsAfter));

	AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(GoneEngineFrame[1]);
	RecorderHash.Add(GoneEngineFrame[2]);
	RecorderHash.Add(NumOwnerResims);
	RecorderHash.Add(NumObserverResims);
}

int32 FNetPhysFlowNpcRegisterLifeSpec::MeasureResimStartAtLostState(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, const TCHAR* When)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	IHost& Host = Fixture.GetHost();
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 FrameAtLoss = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	Fixture.SetDropIncomingPackets(ObserverWorld, true);
	Fixture.TickFrames(1);
	Fixture.SetDropIncomingPackets(ObserverWorld, false);
	Fixture.TickFrames(14);

	/** The oldest frame around the loss the observer's state history has nothing for, while it has the frame before. */
	int32 LostFrame = INDEX_NONE;
	const int32 SearchFrames = 8;
	for (int32 Frame = FrameAtLoss - SearchFrames; Frame <= FrameAtLoss + SearchFrames && LostFrame == INDEX_NONE; ++Frame)
	{
		const bool bHasFrame = Host.GetPawnHistoryEntry(Pawn, ObserverWorld, /*bStateHistory*/ true, Frame).bIsValid;
		const bool bHasFrameBefore = Host.GetPawnHistoryEntry(Pawn, ObserverWorld, /*bStateHistory*/ true, Frame - 1).bIsValid;
		LostFrame = (!bHasFrame && bHasFrameBefore) ? Frame : INDEX_NONE;
	}
	int32 FramesBeforeLostFrame = INDEX_NONE;
	int32 NumSteps = 0;
	if (LostFrame != INDEX_NONE)
	{
		const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(ObserverWorld);
		Fixture.GetRecorder().RequestResim(ObserverWorld, Pawn.Index, LostFrame);
		Fixture.TickFrames(3);
		if (Fixture.GetRecorder().NumResims(ObserverWorld) > NumResimsBefore)
		{
			const FNetPhysResimRow Resim = Fixture.GetRecorder().GetResim(ObserverWorld, NumResimsBefore);
			FramesBeforeLostFrame = LostFrame - Resim.StartServerFrame;
			NumSteps = Resim.NumSteps;
		}
	}
	UE_LOGF(LogNetPhysicsTests, Display, "LostStateProbe Path=%ls When=%ls LostFrameAfterLoss=%d ResimStartsBeforeLostFrame=%d ResimSteps=%d", *GetTestFullName(), When, LostFrame == INDEX_NONE ? INDEX_NONE : LostFrame - FrameAtLoss, FramesBeforeLostFrame, NumSteps);
	RecorderHash.Add(LostFrame == INDEX_NONE ? INDEX_NONE : LostFrame - FrameAtLoss);
	RecorderHash.Add(FramesBeforeLostFrame);
	return FramesBeforeLostFrame;
}

void FNetPhysFlowNpcRegisterLifeSpec::RunRemoveAndAddInOneFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)) || !Fixture.TickUntilSynced())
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

	/** From here on the owner holds one input, so the observer has no reason of its own to resimulate when it loses a frame of them. */
	Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D::ZeroVector);
	Fixture.TickFrames(30);
	const int32 NumObserverResimsBefore = Fixture.GetRecorder().NumResims(ObserverWorld);

	/** Whether a history is registered in the rewind data shows in one place: a resimulation asked for on behalf of the body, at a frame the history has nothing for, starts one frame earlier. */
	const int32 WhileRegistered = MeasureResimStartAtLostState(Pawn, TEXT("registered"));

	Host.ApplyPawnOperation(Pawn, ObserverWorld, ENetPhysPawnOperation::RemoveDataHistory);
	Host.ApplyPawnOperation(Pawn, ObserverWorld, ENetPhysPawnOperation::AddDataHistory);
	Fixture.TickFrames(3);
	const int32 AfterRemoveThenAdd = MeasureResimStartAtLostState(Pawn, TEXT("removed then added in one frame"));

	Host.ApplyPawnOperation(Pawn, ObserverWorld, ENetPhysPawnOperation::AddDataHistory);
	Fixture.TickFrames(3);
	const int32 AfterAddAlone = MeasureResimStartAtLostState(Pawn, TEXT("added alone"));

	Host.ApplyPawnOperation(Pawn, ObserverWorld, ENetPhysPawnOperation::AddDataHistory);
	Host.ApplyPawnOperation(Pawn, ObserverWorld, ENetPhysPawnOperation::RemoveDataHistory);
	Fixture.TickFrames(3);
	const int32 AfterAddThenRemove = MeasureResimStartAtLostState(Pawn, TEXT("added then removed in one frame"));
	const int32 NumObserverResims = Fixture.GetRecorder().NumResims(ObserverWorld) - NumObserverResimsBefore;
	LogValue(TEXT("ObserverResims"), NumObserverResims);

	LogValue(TEXT("ResimStartsBeforeLostFrame.Registered"), WhileRegistered);
	LogValue(TEXT("ResimStartsBeforeLostFrame.RemovedThenAdded"), AfterRemoveThenAdd);
	LogValue(TEXT("ResimStartsBeforeLostFrame.AddedAlone"), AfterAddAlone);
	LogValue(TEXT("ResimStartsBeforeLostFrame.AddedThenRemoved"), AfterAddThenRemove);
	Check(*FString::Printf(TEXT("%s.Script"), *CaseId), WhileRegistered == 1 && AfterAddAlone == 1 && NumObserverResims == 4,
		FString::Printf(TEXT("with its histories registered the observer starts a resimulation asked for at a frame whose state it lost %d frames before that frame, and %d frames before after a lone AddDataHistory; 1 expected both times: the reading tells registered from not. The observer resimulated %d times, the four asked for expected"), WhileRegistered, AfterAddAlone, NumObserverResims));
	CheckNumbered(CaseId, 1, AfterRemoveThenAdd == 0 && AfterAddThenRemove == 0,
		FString::Printf(TEXT("after RemoveDataHistory and AddDataHistory in one frame the resimulation starts %d frames before the lost frame, and %d after AddDataHistory and RemoveDataHistory in one frame; 0 expected both times: the histories end unregistered whatever the order"), AfterRemoveThenAdd, AfterAddThenRemove));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
