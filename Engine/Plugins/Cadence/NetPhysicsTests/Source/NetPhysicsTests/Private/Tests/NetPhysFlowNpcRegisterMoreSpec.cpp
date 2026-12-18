// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"
#include "NetPhysTransportRows.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.NpcRegister, second part: two network physics components on one actor, and the settings a component takes from a settings component. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRegisterMoreSpec, "Flow.NpcRegister", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunTwoComponents(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	/** Counts per message: from the data asset of the pawn's settings component (bFromAsset), or from the console variables with a settings component that has no asset, or with none. Judged says which counts the case is about. */
	void RunCounts(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bHasSettingsComponent, bool bFromAsset, int32 Judged, bool bDynamicInputCount);

	/** What a counts case judges. */
	static constexpr int32 JudgeUpdates = 0;
	static constexpr int32 JudgeStatesOnly = 1;
	static constexpr int32 JudgeRemoteInputsOnly = 2;
	static constexpr int32 JudgeInputsPerCall = 3;
	void RunFlowFlagsOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, bool bFromAsset);
	void RunReliableFlagFromAsset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** Forces a resimulation of six frames on the owner on behalf of Body; returns how many ran and how many inputs and states each of the two drives applied in its steps. */
	int32 MeasureOwnerResim(UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::FNetPhysBodyId First, UE::NetPhysics::Tests::FNetPhysBodyId Second, int32 OutInputs[2], int32 OutStates[2]);
	bool CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr int32 ServerWorld = 0;
	static constexpr int32 OwnerWorld = 1;
	static constexpr int32 ObserverWorld = 2;
	static constexpr int32 NumWorlds = 3;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRegisterMoreSpec)

void FNetPhysFlowNpcRegisterMoreSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("NRG-10 Two network physics components on one actor, one per body, legacy"), [this, Context]()
		{
			RunTwoComponents(Context, TEXT("NRG-10"), ENetPhysPawnModel::Legacy);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-10p Two network physics components on one actor, one per body, payload"), [this, Context]()
		{
			RunTwoComponents(Context, TEXT("NRG-10p"), ENetPhysPawnModel::Payload);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09 Settings component with a data asset: remote inputs and states per update come from the asset, legacy"), [this, Context]()
		{
			RunCounts(Context, TEXT("NRG-09"), ENetPhysPawnModel::Legacy, /*bHasSettingsComponent*/ true, /*bFromAsset*/ true, JudgeUpdates, /*bDynamicInputCount*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09p Settings component with a data asset: states per update come from the asset, payload"), [this, Context]()
		{
			RunCounts(Context, TEXT("NRG-09p"), ENetPhysPawnModel::Payload, /*bHasSettingsComponent*/ true, /*bFromAsset*/ true, JudgeStatesOnly, /*bDynamicInputCount*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09jp Settings component with a data asset: remote inputs per update come from the asset, payload"), [this, Context]()
		{
			RunCounts(Context, TEXT("NRG-09jp"), ENetPhysPawnModel::Payload, /*bHasSettingsComponent*/ true, /*bFromAsset*/ true, JudgeRemoteInputsOnly, /*bDynamicInputCount*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09b Settings component without a data asset: remote inputs and states per update come from the console variables, legacy"), [this, Context]()
		{
			RunCounts(Context, TEXT("NRG-09b"), ENetPhysPawnModel::Legacy, /*bHasSettingsComponent*/ true, /*bFromAsset*/ false, JudgeUpdates, /*bDynamicInputCount*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09bp Settings component without a data asset: remote inputs and states per update come from the console variables, payload"), [this, Context]()
		{
			RunCounts(Context, TEXT("NRG-09bp"), ENetPhysPawnModel::Payload, /*bHasSettingsComponent*/ true, /*bFromAsset*/ false, JudgeUpdates, /*bDynamicInputCount*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09c No settings component: remote inputs and states per update come from the console variables, legacy"), [this, Context]()
		{
			RunCounts(Context, TEXT("NRG-09c"), ENetPhysPawnModel::Legacy, /*bHasSettingsComponent*/ false, /*bFromAsset*/ false, JudgeUpdates, /*bDynamicInputCount*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09g Settings component with a data asset: inputs per call come from the asset while the server does not scale the count, legacy"), [this, Context]()
		{
			RunCounts(Context, TEXT("NRG-09g"), ENetPhysPawnModel::Legacy, /*bHasSettingsComponent*/ true, /*bFromAsset*/ true, JudgeInputsPerCall, /*bDynamicInputCount*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09h Settings component without a data asset: inputs per call come from the console variable while the server does not scale the count, legacy"), [this, Context]()
		{
			RunCounts(Context, TEXT("NRG-09h"), ENetPhysPawnModel::Legacy, /*bHasSettingsComponent*/ true, /*bFromAsset*/ false, JudgeInputsPerCall, /*bDynamicInputCount*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09i Settings component with a data asset: the count of inputs per call the server scales starts from the asset, legacy"), [this, Context]()
		{
			RunCounts(Context, TEXT("NRG-09i"), ENetPhysPawnModel::Legacy, /*bHasSettingsComponent*/ true, /*bFromAsset*/ true, JudgeInputsPerCall, /*bDynamicInputCount*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09d The data asset turns the unreliable flow off while the console variable has it on, legacy"), [this, Context]()
		{
			RunFlowFlagsOff(Context, TEXT("NRG-09d"), /*bFromAsset*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09e Settings component without a data asset: the console variable turns the unreliable flow off, legacy"), [this, Context]()
		{
			RunFlowFlagsOff(Context, TEXT("NRG-09e"), /*bFromAsset*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("NRG-09f The data asset turns the reliable flow on while the console variable has it off, legacy"), [this, Context]()
		{
			RunReliableFlagFromAsset(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

bool FNetPhysFlowNpcRegisterMoreSpec::CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message)
{
	return Check(*FString::Printf(TEXT("%s.%d"), *CaseId, Number), bCondition, Message);
}

int32 FNetPhysFlowNpcRegisterMoreSpec::MeasureOwnerResim(UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::FNetPhysBodyId First, UE::NetPhysics::Tests::FNetPhysBodyId Second, int32 OutInputs[2], int32 OutStates[2])
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;

	IHost& Host = Fixture.GetHost();
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 ResimFromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 6;
	Fixture.RequestResim(Body, OwnerClient, 6);
	Fixture.TickPhysicsFrames(10);
	const FNetPhysBodyId Drives[2] = { First, Second };
	for (int32 DriveIndex = 0; DriveIndex < 2; ++DriveIndex)
	{
		const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Drives[DriveIndex], OwnerWorld);
		OutInputs[DriveIndex] = Count(Rows, ENetPhysPawnCallback::ApplyInput, EStep::Resim, ResimFromFrame - 1);
		OutStates[DriveIndex] = Count(Rows, ENetPhysPawnCallback::ApplyState, EStep::Resim, ResimFromFrame - 1);
	}
	return Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
}

void FNetPhysFlowNpcRegisterMoreSpec::RunTwoComponents(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)) || !Fixture.TickUntilSynced())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const bool bPayload = Model == ENetPhysPawnModel::Payload;
	const ENetPhysPawnChannel StateChannel = bPayload ? ENetPhysPawnChannel::StateCollection : ENetPhysPawnChannel::LegacyStates;
	const ENetPhysPawnChannel RemoteInputChannel = bPayload ? ENetPhysPawnChannel::RemoteInputCollection : ENetPhysPawnChannel::LegacyRemoteInputs;
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bHasSecondBody = true;
	FTransportLog FirstLog;
	const FNetPhysBodyId First = SpawnPawnAndSample(*this, Params, FirstLog);
	if (!First.IsValid())
	{
		return;
	}
	const FNetPhysBodyId Second = Host.GetPawnSecondBody(First);
	int32 NumWorldsWithTwoBodies = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const Chaos::FConstPhysicsObjectHandle FirstObject = Host.GetPhysicsObject(First, WorldIndex);
		const Chaos::FConstPhysicsObjectHandle SecondObject = Second.IsValid() ? Host.GetPhysicsObject(Second, WorldIndex) : nullptr;
		NumWorldsWithTwoBodies += (FirstObject != nullptr && SecondObject != nullptr && FirstObject != SecondObject) ? 1 : 0;
	}
	if (!Check(TEXT("Setup.Second"), Second.IsValid() && NumWorldsWithTwoBodies == NumWorlds, FString::Printf(TEXT("the pawn has a second body, and %d of %d worlds have a physics object for each of the two"), NumWorldsWithTwoBodies, NumWorlds)))
	{
		return;
	}

	int32 NumWorldsWithTwoComponents = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const FNetPhysPawnStatus FirstStatus = Host.GetPawnStatus(First, WorldIndex);
		const FNetPhysPawnStatus SecondStatus = Host.GetPawnStatus(Second, WorldIndex);
		const bool bBothWhole = FirstStatus.bHasPhysicsThreadHalf && SecondStatus.bHasPhysicsThreadHalf && FirstStatus.bHasInputHistory && SecondStatus.bHasInputHistory && FirstStatus.bHasStateHistory && SecondStatus.bHasStateHistory;
		const bool bControlAsExpected = FirstStatus.bIsLocallyControlled == (WorldIndex == OwnerWorld) && SecondStatus.bIsLocallyControlled == (WorldIndex == OwnerWorld);
		NumWorldsWithTwoComponents += (bBothWhole && bControlAsExpected && FirstStatus.InputHistoryId != SecondStatus.InputHistoryId) ? 1 : 0;
	}
	CheckNumbered(CaseId, 1, NumWorldsWithTwoComponents == NumWorlds,
		FString::Printf(TEXT("in %d of %d worlds each of the two components has a physics thread half with an input and a state history of its own, and both are locally controlled on the owner alone"), NumWorldsWithTwoComponents, NumWorlds));

	/** Each drive is fed a move the other never has, on every frame. */
	FTransportLog SecondLog;
	const int32 NumFrames = 60;
	/** Judged from where every machine has the moves of the run: the frames before it carry the zero move of both drives. */
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(ServerWorld) + 12;
	const int32 SecondMoveOffset = 384;
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		const int32 EngineFrame = Fixture.GetEngineFrame();
		Host.SetPawnMoveInputInWorld(First, OwnerWorld, FVector2D(GetUniqueMove(EngineFrame), 0.0));
		Host.SetPawnMoveInputInWorld(Second, OwnerWorld, FVector2D(GetUniqueMove(EngineFrame + SecondMoveOffset), 0.0));
		Fixture.TickFrames(1);
		FirstLog.Sample(Fixture, First);
		SecondLog.Sample(Fixture, Second);
	}

	const int32 JudgedFrames = 20;
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const FNetPhysInputComparison FirstApplied = CompareLastInputs(Fixture, First, OwnerWorld, JudgedFrames);
	const FNetPhysInputComparison SecondApplied = CompareLastInputs(Fixture, Second, OwnerWorld, JudgedFrames);
	const FNetPhysInputComparison Crossed = CompareAppliedInputs(Host.GetPawnCallbackRows(First, ServerWorld), Host.GetPawnCallbackRows(Second, OwnerWorld), ToFrame - JudgedFrames + 1, ToFrame);
	CheckNumbered(CaseId, 2, FirstApplied.NumServerFrames == JudgedFrames && FirstApplied.NumEqual == JudgedFrames && SecondApplied.NumServerFrames == JudgedFrames && SecondApplied.NumEqual == JudgedFrames && Crossed.NumEqual == 0,
		FString::Printf(TEXT("owner to server, on the last %d frames: for the first component %s; for the second %s; %d of the inputs the first applied are the ones built for the second, expected none"),
			JudgedFrames, *DescribeInputs(FirstApplied), *DescribeInputs(SecondApplied), Crossed.NumEqual));

	/** Measured 46 to 48 frames; the floor is that over 1.5. */
	const int32 MinFrames = 30;
	const FChannelComparison FirstInputs = Compare(FirstLog.Get(ObserverWorld, RemoteInputChannel), FirstLog.Get(ServerWorld, RemoteInputChannel), FromFrame);
	const FChannelComparison SecondInputs = Compare(SecondLog.Get(ObserverWorld, RemoteInputChannel), SecondLog.Get(ServerWorld, RemoteInputChannel), FromFrame);
	const FChannelComparison FirstStates = Compare(FirstLog.Get(OwnerWorld, StateChannel), FirstLog.Get(ServerWorld, StateChannel), FromFrame);
	const FChannelComparison SecondStates = Compare(SecondLog.Get(OwnerWorld, StateChannel), SecondLog.Get(ServerWorld, StateChannel), FromFrame);
	const FChannelComparison CrossedInputs = Compare(FirstLog.Get(ObserverWorld, RemoteInputChannel), SecondLog.Get(ServerWorld, RemoteInputChannel), FromFrame);
	LogValue(TEXT("FirstObserverRemoteInputFrames"), FirstInputs.NumFrames);
	LogValue(TEXT("SecondObserverRemoteInputFrames"), SecondInputs.NumFrames);
	LogValue(TEXT("FirstOwnerStateFrames"), FirstStates.NumFrames);
	LogValue(TEXT("SecondOwnerStateFrames"), SecondStates.NumFrames);
	CheckNumbered(CaseId, 3, FirstInputs.IsClean() && SecondInputs.IsClean() && FirstStates.IsClean() && SecondStates.IsClean()
			&& FirstInputs.NumFrames >= MinFrames && SecondInputs.NumFrames >= MinFrames && FirstStates.NumFrames >= MinFrames && SecondStates.NumFrames >= MinFrames && CrossedInputs.NumDifferent == CrossedInputs.NumFrames,
		FString::Printf(TEXT("server to the clients: remote inputs of the first component on the observer: %s; of the second: %s; states of the first on the owner: %s; of the second: %s; %d of %d remote inputs of the first have the value the second has for the frame, expected none; expected at least %d frames on each channel and nothing its own server component did not hold"),
			*DescribeComparison(FirstInputs), *DescribeComparison(SecondInputs), *DescribeComparison(FirstStates), *DescribeComparison(SecondStates), CrossedInputs.NumFrames - CrossedInputs.NumDifferent, CrossedInputs.NumFrames, MinFrames));

	const int32 FirstObserverInputs = Count(Host.GetPawnCallbackRows(First, ObserverWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward);
	const int32 SecondObserverInputs = Count(Host.GetPawnCallbackRows(Second, ObserverWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward);
	CheckNumbered(CaseId, 4, FirstObserverInputs > 0 && SecondObserverInputs > 0,
		FString::Printf(TEXT("the observer applied %d inputs of the first component and %d of the second in forward steps, expected some of each"), FirstObserverInputs, SecondObserverInputs));

	/** A resimulation asked for on behalf of either body replays both components: each applies its inputs, and a state the server sent. */
	int32 InputsForFirst[2] = { 0, 0 };
	int32 StatesForFirst[2] = { 0, 0 };
	int32 InputsForSecond[2] = { 0, 0 };
	int32 StatesForSecond[2] = { 0, 0 };
	const int32 ResimsForFirst = MeasureOwnerResim(First, First, Second, InputsForFirst, StatesForFirst);
	const int32 ResimsForSecond = MeasureOwnerResim(Second, First, Second, InputsForSecond, StatesForSecond);
	LogValue(TEXT("ResimsForFirstBody"), ResimsForFirst);
	LogValue(TEXT("ResimsForSecondBody"), ResimsForSecond);
	const bool bFirstResimWhole = ResimsForFirst >= 1 && InputsForFirst[0] >= 1 && InputsForFirst[1] >= 1 && StatesForFirst[0] >= 1 && StatesForFirst[1] >= 1;
	const bool bSecondResimWhole = ResimsForSecond >= 1 && InputsForSecond[0] >= 1 && InputsForSecond[1] >= 1 && StatesForSecond[0] >= 1 && StatesForSecond[1] >= 1;
	CheckNumbered(CaseId, 5, bFirstResimWhole && bSecondResimWhole,
		FString::Printf(TEXT("owner resimulations: on behalf of the first body %d ran, applying %d inputs and %d states for the first component and %d inputs and %d states for the second; on behalf of the second body %d ran, applying %d and %d for the first and %d and %d for the second; expected at least one resimulation each and at least one input and one state of each component in both"),
			ResimsForFirst, InputsForFirst[0], StatesForFirst[0], InputsForFirst[1], StatesForFirst[1], ResimsForSecond, InputsForSecond[0], StatesForSecond[0], InputsForSecond[1], StatesForSecond[1]));

	/** Not judged: only the root body of an actor has replicated movement, so nothing corrects the second body on a client. */
	int32 NumFramesCompared = 0;
	LogValue(TEXT("SecondBodyOwnerErrorCm"), Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Second.Index, ToFrame - JudgedFrames, ToFrame, ENetPhysPass::First, NumFramesCompared));

	NpcRows::AddToHash(RecorderHash, FirstApplied);
	NpcRows::AddToHash(RecorderHash, SecondApplied);
	TransportRows::AddToHash(RecorderHash, FirstInputs);
	TransportRows::AddToHash(RecorderHash, SecondInputs);
	TransportRows::AddToHash(RecorderHash, FirstStates);
	TransportRows::AddToHash(RecorderHash, SecondStates);
	RecorderHash.Add(NumWorldsWithTwoComponents);
	RecorderHash.Add(bFirstResimWhole ? 1 : 0);
	RecorderHash.Add(bSecondResimWhole ? 1 : 0);
}

void FNetPhysFlowNpcRegisterMoreSpec::RunCounts(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bHasSettingsComponent, bool bFromAsset, int32 Judged, bool bDynamicInputCount)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;

	/** Redundant entries: 4, 3 and 2 where the counts come from the asset, against 3, 2 and 1 in the console variables; the engine defaults are 2, 1 and 0. */
	const int32 RedundantInputs = bFromAsset ? 4 : 3;
	const int32 RedundantRemoteInputs = bFromAsset ? 3 : 2;
	const int32 RedundantStates = bFromAsset ? 2 : 1;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.RedundantInputs"), TEXT("3") });
	Options.CVars.Add({ TEXT("np2.Resim.RedundantRemoteInputs"), TEXT("2") });
	Options.CVars.Add({ TEXT("np2.Resim.RedundantStates"), TEXT("1") });
	/** The engine documents the redundant inputs as in force only while the server does not scale the count of inputs per call by itself. */
	Options.CVars.Add({ TEXT("np2.Resim.DynamicInputReplicationScaling.Enabled"), bDynamicInputCount ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options) || !Fixture.TickUntilSynced())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const bool bPayload = Model == ENetPhysPawnModel::Payload;
	const ENetPhysPawnChannel StateChannel = bPayload ? ENetPhysPawnChannel::StateCollection : ENetPhysPawnChannel::LegacyStates;
	const ENetPhysPawnChannel RemoteInputChannel = bPayload ? ENetPhysPawnChannel::RemoteInputCollection : ENetPhysPawnChannel::LegacyRemoteInputs;
	const ENetPhysPawnChannel ClientInputChannel = bPayload ? ENetPhysPawnChannel::OwnerInputCollection : ENetPhysPawnChannel::LegacyClientInputs;
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	Params.bHasSettings = bHasSettingsComponent;
	Params.Settings.bHasAsset = bFromAsset;
	Params.Settings.bOverrideRedundantInputs = bFromAsset;
	Params.Settings.RedundantInputs = RedundantInputs;
	Params.Settings.bOverrideRedundantRemoteInputs = bFromAsset;
	Params.Settings.RedundantRemoteInputs = RedundantRemoteInputs;
	Params.Settings.bOverrideRedundantStates = bFromAsset;
	Params.Settings.RedundantStates = RedundantStates;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 20, Log);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	/** The fullest message of each channel over the run: how many entries one message carried. */
	int32 OwnerInputsPerCall = 0;
	int32 ServerRemoteInputsHeld = 0;
	int32 ObserverRemoteInputsPerUpdate = 0;
	int32 ObserverStatesPerUpdate = 0;
	int32 OwnerStatesPerUpdate = 0;
	for (int32 Index = 0; Index < 60; ++Index)
	{
		TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 1, Log);
		OwnerInputsPerCall = FMath::Max(OwnerInputsPerCall, Host.GetPawnChannelEntries(Pawn, OwnerWorld, ClientInputChannel).Num());
		ServerRemoteInputsHeld = FMath::Max(ServerRemoteInputsHeld, Host.GetPawnChannelEntries(Pawn, ServerWorld, RemoteInputChannel).Num());
		ObserverRemoteInputsPerUpdate = FMath::Max(ObserverRemoteInputsPerUpdate, Host.GetPawnChannelEntries(Pawn, ObserverWorld, RemoteInputChannel).Num());
		ObserverStatesPerUpdate = FMath::Max(ObserverStatesPerUpdate, Host.GetPawnChannelEntries(Pawn, ObserverWorld, StateChannel).Num());
		OwnerStatesPerUpdate = FMath::Max(OwnerStatesPerUpdate, Host.GetPawnChannelEntries(Pawn, OwnerWorld, StateChannel).Num());
	}
	const int32 ServerRemoteInputSlots = Host.GetPawnChannelSize(Pawn, ServerWorld, RemoteInputChannel);
	const int32 ServerStateSlots = Host.GetPawnChannelSize(Pawn, ServerWorld, StateChannel);
	const int32 ServerInputsPerCall = Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner;
	const int32 OwnerInputsToNetwork = Host.GetPawnTransportStatus(Pawn, OwnerWorld).InputsToNetworkOwner;
	LogValue(TEXT("OwnerInputsPerCall"), OwnerInputsPerCall);
	LogValue(TEXT("ServerInputsPerCallAsked"), ServerInputsPerCall);
	LogValue(TEXT("OwnerInputsPerCallHeld"), OwnerInputsToNetwork);
	LogValue(TEXT("ServerRemoteInputSlots"), ServerRemoteInputSlots);
	LogValue(TEXT("ServerRemoteInputsHeld"), ServerRemoteInputsHeld);
	LogValue(TEXT("ObserverRemoteInputsPerUpdate"), ObserverRemoteInputsPerUpdate);
	LogValue(TEXT("ServerStateSlots"), ServerStateSlots);
	LogValue(TEXT("ObserverStatesPerUpdate"), ObserverStatesPerUpdate);
	LogValue(TEXT("OwnerStatesPerUpdate"), OwnerStatesPerUpdate);

	const TCHAR* Source = bFromAsset ? TEXT("the data asset") : TEXT("the console variables");
	if (Judged == JudgeUpdates || Judged == JudgeRemoteInputsOnly)
	{
		CheckNumbered(CaseId, 1, ServerRemoteInputSlots == RedundantRemoteInputs + 1 && ObserverRemoteInputsPerUpdate == RedundantRemoteInputs + 1,
			FString::Printf(TEXT("remote inputs per update: the server's channel has room for %d and held up to %d, and the observer got up to %d at once; expected %d, one more than the redundant remote inputs of %s"),
				ServerRemoteInputSlots, ServerRemoteInputsHeld, ObserverRemoteInputsPerUpdate, RedundantRemoteInputs + 1, Source));
	}
	if (Judged == JudgeUpdates || Judged == JudgeStatesOnly)
	{
		CheckNumbered(CaseId, 2, ServerStateSlots == RedundantStates + 1 && ObserverStatesPerUpdate == RedundantStates + 1 && OwnerStatesPerUpdate == RedundantStates + 1,
			FString::Printf(TEXT("states per update: the server's channel has room for %d, the observer got up to %d at once and the owner %d; expected %d, one more than the redundant states of %s"), ServerStateSlots, ObserverStatesPerUpdate, OwnerStatesPerUpdate, RedundantStates + 1, Source));
	}
	if (Judged == JudgeInputsPerCall)
	{
		CheckNumbered(CaseId, 3, OwnerInputsPerCall == RedundantInputs + 1,
			FString::Printf(TEXT("inputs per call, with the server scaling the count %d: the owner handed its call up to %d inputs at once (the server asks for %d, the owner holds %d); expected %d, one more than the redundant inputs of %s"),
				bDynamicInputCount ? 1 : 0, OwnerInputsPerCall, ServerInputsPerCall, OwnerInputsToNetwork, RedundantInputs + 1, Source));
	}

	/** With more entries per message the flow is the same flow. */
	const FNetPhysInputComparison Applied = CompareLastInputs(Fixture, Pawn, OwnerWorld, 20);
	const FChannelComparison ObserverInputs = Compare(Log.Get(ObserverWorld, RemoteInputChannel), Log.Get(ServerWorld, RemoteInputChannel));
	const FChannelComparison ObserverStates = Compare(Log.Get(ObserverWorld, StateChannel), Log.Get(ServerWorld, StateChannel));
	const int32 Margin = 12;
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1 - Margin;
	const int32 MissingInputs = Log.Get(ObserverWorld, RemoteInputChannel).CountMissingFrames(FromFrame, ToFrame);
	LogValue(TEXT("ObserverRemoteInputFramesMissing"), MissingInputs);
	if (Judged != JudgeRemoteInputsOnly && Judged != JudgeInputsPerCall)
	{
		CheckNumbered(CaseId, 4, Applied.NumServerFrames == 20 && Applied.NumEqual == 20 && ObserverInputs.IsClean() && ObserverStates.IsClean() && MissingInputs == 0,
			FString::Printf(TEXT("the flow: on the server's last 20 frames %s; the observer's remote inputs: %s, %d frames missing; its states: %s; expected the owner's input on every frame and nothing wrong or missing"),
				*DescribeInputs(Applied), *DescribeComparison(ObserverInputs), MissingInputs, *DescribeComparison(ObserverStates)));
	}

	RecorderHash.Add(OwnerInputsPerCall);
	RecorderHash.Add(ObserverRemoteInputsPerUpdate);
	RecorderHash.Add(ObserverStatesPerUpdate);
	NpcRows::AddToHash(RecorderHash, Applied);
	RecorderHash.Add(MissingInputs);
}

void FNetPhysFlowNpcRegisterMoreSpec::RunFlowFlagsOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, bool bFromAsset)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;

	/** Either the asset says off while the console variable says on, or a settings component without an asset leaves it to the console variable, which says off. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.EnableUnreliableFlow"), bFromAsset ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options) || !Fixture.TickUntilSynced())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	if (bFromAsset)
	{
		Params.bHasFlowFlags = true;
		Params.FlowFlags.bOverrideUnreliableFlow = true;
		Params.FlowFlags.bUnreliableFlow = false;
	}
	else
	{
		Params.bHasSettings = true;
		Params.Settings.bHasAsset = false;
	}
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	const int32 NumFrames = 60;
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, NumFrames, Log);

	int32 NumSamplesWithData = 0;
	int32 NumReceivedRows = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		for (int32 ChannelIndex = 0; ChannelIndex < NumChannels; ++ChannelIndex)
		{
			NumSamplesWithData += Log.Get(WorldIndex, static_cast<ENetPhysPawnChannel>(ChannelIndex)).NumSamplesWithData;
		}
		const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Pawn, WorldIndex);
		for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
		{
			NumReceivedRows += (IsDataCallback(Rows[RowIndex].Kind) && (Rows[RowIndex].Flags & 1) != 0) ? 1 : 0;
		}
	}
	const int32 OwnerBuiltInputs = Count(Host.GetPawnCallbackRows(Pawn, OwnerWorld), ENetPhysPawnCallback::BuildInput, EStep::Forward);
	CheckNumbered(CaseId, 1, NumSamplesWithData == 0 && NumReceivedRows == 0 && OwnerBuiltInputs >= NumFrames,
		FString::Printf(TEXT("with the unreliable flow off by %s the channels of the component held data in %d samples and the consumers were handed received data in %d callbacks, while the owner built %d inputs; expected nothing sent and at least %d inputs built"),
			bFromAsset ? TEXT("the data asset") : TEXT("the console variable"), NumSamplesWithData, NumReceivedRows, OwnerBuiltInputs, NumFrames));
	RecorderHash.Add(NumSamplesWithData);
	RecorderHash.Add(NumReceivedRows);
}

void FNetPhysFlowNpcRegisterMoreSpec::RunReliableFlagFromAsset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)) || !Fixture.TickUntilSynced())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.bHasFlowFlags = true;
	Params.FlowFlags.bOverrideReliableFlow = true;
	Params.FlowFlags.bReliableFlow = true;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	Host.ApplyPawnOperation(Pawn, OwnerWorld, ENetPhysPawnOperation::FlagEveryFourthFrameImportant);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 20, Log);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FTransportLog FlaggedLog;
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 40, FlaggedLog);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 1;

	/** With the reliable flow on the owner hands the entries it flagged to its reliable call and keeps them out of the unreliable one. */
	int32 NumImportantFrames = 0;
	int32 NumOnReliableCall = 0;
	int32 NumOnUnreliableCall = 0;
	int32 NumPlainOnReliableCall = 0;
	const FChannelLog& ReliableLog = FlaggedLog.Get(OwnerWorld, ENetPhysPawnChannel::LegacyImportantInputs);
	const FChannelLog& UnreliableLog = FlaggedLog.Get(OwnerWorld, ENetPhysPawnChannel::LegacyClientInputs);
	for (int32 Frame = FromFrame; Frame <= ToFrame; ++Frame)
	{
		const bool bImportant = (Frame % 4) == 0;
		NumImportantFrames += bImportant ? 1 : 0;
		NumOnReliableCall += (bImportant && ReliableLog.ValueByFrame.Contains(Frame)) ? 1 : 0;
		NumOnUnreliableCall += (bImportant && UnreliableLog.ValueByFrame.Contains(Frame)) ? 1 : 0;
		NumPlainOnReliableCall += (!bImportant && ReliableLog.ValueByFrame.Contains(Frame)) ? 1 : 0;
	}
	LogValue(TEXT("ImportantFrames"), NumImportantFrames);
	LogValue(TEXT("ImportantFramesOnReliableCall"), NumOnReliableCall);
	LogValue(TEXT("ImportantFramesOnUnreliableCall"), NumOnUnreliableCall);
	Check(TEXT("NRG-09f.1"), NumImportantFrames >= 8 && NumOnReliableCall == NumImportantFrames && NumOnUnreliableCall == 0 && NumPlainOnReliableCall == 0,
		FString::Printf(TEXT("with the reliable flow on by the data asset alone: of the %d frames whose input the owner flagged important, %d were handed to its reliable call and %d to its unreliable call, and %d other frames to the reliable call; expected every flagged frame on the reliable call and on that one alone"),
			NumImportantFrames, NumOnReliableCall, NumOnUnreliableCall, NumPlainOnReliableCall));
	RecorderHash.Add(NumImportantFrames);
	RecorderHash.Add(NumOnReliableCall);
	RecorderHash.Add(NumOnUnreliableCall);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
