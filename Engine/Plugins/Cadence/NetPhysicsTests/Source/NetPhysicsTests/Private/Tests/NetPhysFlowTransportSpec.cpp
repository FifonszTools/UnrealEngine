// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"
#include "NetPhysTransportRows.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::FlowTransport
{
	/** The channels one data model uses, by what they carry. */
	struct FModelChannels
	{
		ENetPhysPawnChannel States = ENetPhysPawnChannel::LegacyStates;
		ENetPhysPawnChannel RemoteInputs = ENetPhysPawnChannel::LegacyRemoteInputs;
		ENetPhysPawnChannel OwnerInputs = ENetPhysPawnChannel::LegacyOwnerInputs;
		/** What the owner hands its input call to the server. */
		ENetPhysPawnChannel ClientInputs = ENetPhysPawnChannel::LegacyClientInputs;
	};

	static FModelChannels GetChannels(ENetPhysPawnModel Model)
	{
		FModelChannels Channels;
		if (Model == ENetPhysPawnModel::Payload)
		{
			Channels.States = ENetPhysPawnChannel::StateCollection;
			Channels.RemoteInputs = ENetPhysPawnChannel::RemoteInputCollection;
			Channels.OwnerInputs = ENetPhysPawnChannel::OwnerInputCollection;
			Channels.ClientInputs = ENetPhysPawnChannel::OwnerInputCollection;
		}
		return Channels;
	}

	static bool IsPayloadChannel(int32 ChannelIndex)
	{
		return ChannelIndex >= static_cast<int32>(ENetPhysPawnChannel::StateCollection);
	}

	static const TCHAR* GetName(EReplicationSystem System)
	{
		return System == EReplicationSystem::Iris ? TEXT("Iris") : TEXT("the generic replication system");
	}

	static const TCHAR* UnreliableFlowCVar = TEXT("np2.Resim.EnableUnreliableFlow");
	static const TCHAR* PushModelCVar = TEXT("Net.IsPushModelEnabled");
}

/** Flow.Transport: which property and which call of the network physics component carries its inputs and states to which machine, per data model and replication system. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTransportSpec, "Flow.Transport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	/** Worlds on one replication system, synced (checks Setup.System and the fixture's own). */
	bool SetUpWorlds(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options);
	void RunStatement(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, const FString& CaseId, ENetPhysPawnModel Model);
	void RunUnreliableFlowOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunRouting(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	bool CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr int32 ServerWorld = 0;
	static constexpr int32 OwnerWorld = 1;
	static constexpr int32 ObserverWorld = 2;
	static constexpr int32 NumWorlds = 3;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTransportSpec)

void FNetPhysFlowTransportSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);
	});
}

void FNetPhysFlowTransportSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString Suffix = NpcRows::GetIdSuffix(Model);
	const FString ModelName = NpcRows::GetName(Model);

	const FString IrisId = FString::Printf(TEXT("TRN-01%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Which property and call carries the pawn's data on Iris, %s"), *IrisId, *ModelName), [this, Context, IrisId, Model]()
	{
		RunStatement(MakeFixtureOptions(Context), IrisId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString GenericId = FString::Printf(TEXT("TRN-02%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Which property and call carries the pawn's data on the generic replication system, %s"), *GenericId, *ModelName), [this, Context, GenericId, Model]()
	{
		FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
		Options.Worlds.ReplicationSystem = EReplicationSystem::Generic;
		RunStatement(Options, GenericId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString FlowOffId = FString::Printf(TEXT("TRN-06%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Unreliable flow off: nothing is sent, %s"), *FlowOffId, *ModelName), [this, Context, FlowOffId, Model]()
	{
		RunUnreliableFlowOff(Context, FlowOffId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString PushOffId = FString::Printf(TEXT("TRN-06b%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Push model off: the same data on the same channels, %s"), *PushOffId, *ModelName), [this, Context, PushOffId, Model]()
	{
		FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
		Options.CVars.Add({ FString(UE::NetPhysics::Tests::Private::FlowTransport::PushModelCVar), TEXT("0") });
		RunStatement(Options, PushOffId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString PushOnId = FString::Printf(TEXT("TRN-06c%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Push model on: the same data on the same channels, %s"), *PushOnId, *ModelName), [this, Context, PushOnId, Model]()
	{
		FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
		Options.CVars.Add({ FString(UE::NetPhysics::Tests::Private::FlowTransport::PushModelCVar), TEXT("1") });
		RunStatement(Options, PushOnId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString RoutingId = FString::Printf(TEXT("TRN-03%s"), *Suffix);
	Case(FString::Printf(TEXT("%s Property routing by ownership, %s"), *RoutingId, *ModelName), [this, Context, RoutingId, Model]()
	{
		RunRouting(Context, RoutingId, Model);
	}, ENetPhysHostCapability::Pawn);
}

bool FNetPhysFlowTransportSpec::CheckNumbered(const FString& CaseId, int32 Number, bool bCondition, const FString& Message)
{
	return Check(*FString::Printf(TEXT("%s.%d"), *CaseId, Number), bCondition, Message);
}

bool FNetPhysFlowTransportSpec::SetUpWorlds(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	const bool bWantsIris = Options.Worlds.ReplicationSystem == EReplicationSystem::Iris;
	int32 NumWorldsOnIris = 0;
	int32 NumWorldsWithDriver = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const UWorld* World = Fixture.GetWorld(WorldIndex);
		const UNetDriver* NetDriver = World ? World->GetNetDriver() : nullptr;
		NumWorldsWithDriver += NetDriver != nullptr ? 1 : 0;
		NumWorldsOnIris += (NetDriver != nullptr && NetDriver->IsUsingIrisReplication()) ? 1 : 0;
	}
	LogValue(TEXT("WorldsOnIris"), NumWorldsOnIris);
	const bool bSystemAsAsked = NumWorldsWithDriver == Fixture.NumWorlds() && NumWorldsOnIris == (bWantsIris ? Fixture.NumWorlds() : 0);
	if (!Check(TEXT("Setup.System"), bSystemAsAsked, FString::Printf(TEXT("%d of %d worlds have a net driver and %d of them replicate with Iris; asked for %s"),
		NumWorldsWithDriver, Fixture.NumWorlds(), NumWorldsOnIris, UE::NetPhysics::Tests::Private::FlowTransport::GetName(Options.Worlds.ReplicationSystem))))
	{
		return false;
	}
	return Fixture.TickUntilSynced();
}

void FNetPhysFlowTransportSpec::RunStatement(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransport;

	const IConsoleVariable* PushModel = IConsoleManager::Get().FindConsoleVariable(PushModelCVar, /*bTrackFrequentCalls*/ false);
	LogValue(TEXT("PushModelBeforeSetUp"), PushModel ? PushModel->GetInt() : -1);
	if (!SetUpWorlds(Options))
	{
		return;
	}
	LogValue(TEXT("PushModel"), PushModel ? PushModel->GetInt() : -1);
	LogValue(TEXT("SyncedAtEngineFrame"), Fixture.GetEngineFrame());
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	LogValue(TEXT("PawnControlledAtEngineFrame"), Fixture.GetEngineFrame());
	IHost& Host = Fixture.GetHost();
	const FModelChannels Channels = GetChannels(Model);
	const bool bPayload = Model == ENetPhysPawnModel::Payload;

	const int32 NumFrames = 60;
	/** Measured 54 to 58 frames per channel over the 60 frames (62 for the states on the generic system); the floor is that over 1.5. */
	const int32 MinFrames = 36;
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, NumFrames, Log);

	/** For a pawn a client controls the server writes its remote input channel in the body of the owner's input call and nowhere else. */
	const FChannelComparison InputCall = Compare(Log.Get(ServerWorld, Channels.RemoteInputs), Log.Get(OwnerWorld, Channels.ClientInputs));
	LogValue(TEXT("InputCallFrames"), InputCall.NumFrames);
	CheckNumbered(CaseId, 1, InputCall.IsClean() && InputCall.NumFrames >= MinFrames && InputCall.NumDistinctValues >= MinFrames,
		FString::Printf(TEXT("owner to server, the input call: the server's remote input channel against what the owner handed its call: %s; expected at least %d frames, each with its own value, and nothing else"), *DescribeComparison(InputCall), MinFrames));

	const FChannelComparison OwnerStates = Compare(Log.Get(OwnerWorld, Channels.States), Log.Get(ServerWorld, Channels.States));
	const FChannelComparison ObserverStates = Compare(Log.Get(ObserverWorld, Channels.States), Log.Get(ServerWorld, Channels.States));
	LogValue(TEXT("OwnerStateFrames"), OwnerStates.NumFrames);
	LogValue(TEXT("ObserverStateFrames"), ObserverStates.NumFrames);
	CheckNumbered(CaseId, 2, OwnerStates.IsClean() && ObserverStates.IsClean() && OwnerStates.NumFrames >= MinFrames && ObserverStates.NumFrames >= MinFrames,
		FString::Printf(TEXT("server to every client, the state channel: the owner holds %s; the observer holds %s; expected at least %d frames each and nothing the server did not hold"), *DescribeComparison(OwnerStates), *DescribeComparison(ObserverStates), MinFrames));

	const FChannelComparison ObserverInputs = Compare(Log.Get(ObserverWorld, Channels.RemoteInputs), Log.Get(ServerWorld, Channels.RemoteInputs));
	LogValue(TEXT("ObserverRemoteInputFrames"), ObserverInputs.NumFrames);
	CheckNumbered(CaseId, 3, ObserverInputs.IsClean() && ObserverInputs.NumFrames >= MinFrames && ObserverInputs.NumDistinctValues >= MinFrames,
		FString::Printf(TEXT("server to the observer, the remote input channel: the observer holds %s; expected at least %d frames, each with its own value, and nothing the server did not hold"), *DescribeComparison(ObserverInputs), MinFrames));

	/** The registration picks the channels: nothing may show in a channel of the other data model on any machine. */
	int32 NumOtherModelSamples = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		for (int32 ChannelIndex = 0; ChannelIndex < NumChannels; ++ChannelIndex)
		{
			if (IsPayloadChannel(ChannelIndex) != bPayload)
			{
				NumOtherModelSamples += Log.Get(WorldIndex, static_cast<ENetPhysPawnChannel>(ChannelIndex)).NumSamplesWithData;
			}
		}
	}
	CheckNumbered(CaseId, 4, NumOtherModelSamples == 0, FString::Printf(TEXT("the channels of the other data model held data in %d samples over %d frames and 3 worlds, expected none"), NumOtherModelSamples, NumFrames));

	if (!bPayload)
	{
		/** Legacy alone: the delta source of each side goes to every client, and each client stores it under the server's ring index. */
		const FChannelComparison OwnerSourceInput = Compare(Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput));
		const FChannelComparison ObserverSourceInput = Compare(Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceInput));
		const FChannelComparison OwnerSourceState = Compare(Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyDeltaSourceState), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceState));
		const FChannelComparison ObserverSourceState = Compare(Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyDeltaSourceState), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyDeltaSourceState));
		const FNetPhysPawnTransportStatus ServerStatus = Host.GetPawnTransportStatus(Pawn, ServerWorld);
		const FNetPhysPawnTransportStatus OwnerStatus = Host.GetPawnTransportStatus(Pawn, OwnerWorld);
		const FNetPhysPawnTransportStatus ObserverStatus = Host.GetPawnTransportStatus(Pawn, ObserverWorld);
		const bool bSourcesArrived = OwnerSourceInput.IsClean() && ObserverSourceInput.IsClean() && OwnerSourceState.IsClean() && ObserverSourceState.IsClean()
			&& OwnerSourceInput.NumFrames >= 1 && ObserverSourceInput.NumFrames >= 1 && OwnerSourceState.NumFrames >= 1 && ObserverSourceState.NumFrames >= 1;
		const bool bIndicesAgree = OwnerStatus.DeltaSourceInputIndex == ServerStatus.DeltaSourceInputIndex && ObserverStatus.DeltaSourceInputIndex == ServerStatus.DeltaSourceInputIndex
			&& OwnerStatus.DeltaSourceStateIndex == ServerStatus.DeltaSourceStateIndex && ObserverStatus.DeltaSourceStateIndex == ServerStatus.DeltaSourceStateIndex;
		CheckNumbered(CaseId, 5, bSourcesArrived && bIndicesAgree,
			FString::Printf(TEXT("server to every client, the delta sources: input source on the owner: %s; on the observer: %s; state source on the owner: %s; on the observer: %s; ring index of the input source server %d, owner %d, observer %d, of the state source %d, %d, %d; expected at least one source each, equal to the server's, under the server's index"),
				*DescribeComparison(OwnerSourceInput), *DescribeComparison(ObserverSourceInput), *DescribeComparison(OwnerSourceState), *DescribeComparison(ObserverSourceState),
				ServerStatus.DeltaSourceInputIndex, OwnerStatus.DeltaSourceInputIndex, ObserverStatus.DeltaSourceInputIndex, ServerStatus.DeltaSourceStateIndex, OwnerStatus.DeltaSourceStateIndex, ObserverStatus.DeltaSourceStateIndex));
		AddToHash(RecorderHash, OwnerSourceInput);
		AddToHash(RecorderHash, ObserverSourceState);
	}

	/** What arrives is what the consumers get: the server applies the owner's inputs, the observer applies them, and a resimulation on the owner applies a server state. */
	const int32 JudgedFrames = 20;
	const FNetPhysInputComparison Applied = CompareLastInputs(Fixture, Pawn, OwnerWorld, JudgedFrames);
	const int32 ObserverApplyInputs = Count(Host.GetPawnCallbackRows(Pawn, ObserverWorld), ENetPhysPawnCallback::ApplyInput, EStep::Forward);
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 ResimFromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 6;
	Fixture.RequestResim(Pawn, OwnerClient, 6);
	Fixture.TickPhysicsFrames(10);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	const int32 ResimApplyStates = Count(OwnerRows, ENetPhysPawnCallback::ApplyState, EStep::Resim, ResimFromFrame - 1);
	const int32 ResimApplyInputs = Count(OwnerRows, ENetPhysPawnCallback::ApplyInput, EStep::Resim, ResimFromFrame - 1);
	CheckNumbered(CaseId, 6, Applied.NumServerFrames == JudgedFrames && Applied.NumEqual == JudgedFrames && ObserverApplyInputs > 0 && NumResims >= 1 && ResimApplyStates >= 1 && ResimApplyInputs >= 1,
		FString::Printf(TEXT("the consumers: on its last %d frames %s; the observer applied %d inputs in forward steps, expected some; %d resimulations ran on the owner with %d states and %d inputs applied, expected at least one of each"),
			JudgedFrames, *DescribeInputs(Applied), ObserverApplyInputs, NumResims, ResimApplyStates, ResimApplyInputs));

	AddToHash(RecorderHash, InputCall);
	AddToHash(RecorderHash, OwnerStates);
	AddToHash(RecorderHash, ObserverStates);
	AddToHash(RecorderHash, ObserverInputs);
	RecorderHash.Add(NumOtherModelSamples);
	NpcRows::AddToHash(RecorderHash, Applied);
	RecorderHash.Add(ResimApplyStates);
	RecorderHash.Add(ResimApplyInputs);
}

void FNetPhysFlowTransportSpec::RunRouting(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransport;

	if (!SetUpWorlds(MakeFixtureOptions(Context)))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FModelChannels Channels = GetChannels(Model);
	const bool bPayload = Model == ENetPhysPawnModel::Payload;

	/** The owner channel only carries inputs the server altered, so the owner goes silent for longer than its redundant inputs and the server's buffer cover. */
	const int32 NumSilentFrames = 8;
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 40, Log);
	const int32 SilentFromFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	Fixture.SetDropPackets(OwnerWorld, true);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, NumSilentFrames, Log);
	Fixture.SetDropPackets(OwnerWorld, false);
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, 40, Log);

	const int32 ServerAlteredFrames = Log.Get(ServerWorld, Channels.OwnerInputs).CountFramesFrom(SilentFromFrame);
	const int32 OwnerAlteredFrames = Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyOwnerInputs).CountFramesFrom(SilentFromFrame);
	LogValue(TEXT("ServerOwnerChannelFrames"), ServerAlteredFrames);
	LogValue(TEXT("OwnerOwnerChannelFrames"), OwnerAlteredFrames);
	if (!Check(TEXT("Setup.Altered"), ServerAlteredFrames > 0 && (bPayload || OwnerAlteredFrames > 0),
		FString::Printf(TEXT("the server put inputs of %d frames from frame %d on into the owner channel, where the owner fell silent for %d frames, and the owner's legacy owner channel held %d of them; expected some, so the channel is in use"), ServerAlteredFrames, SilentFromFrame, NumSilentFrames, OwnerAlteredFrames)))
	{
		return;
	}

	const int32 OwnerRemoteSamples = Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyRemoteInputs).NumSamplesWithData + Log.Get(OwnerWorld, ENetPhysPawnChannel::RemoteInputCollection).NumSamplesWithData;
	const int32 ObserverRemoteFrames = Log.Get(ObserverWorld, Channels.RemoteInputs).NumFrames();
	CheckNumbered(CaseId, 1, OwnerRemoteSamples == 0 && ObserverRemoteFrames > 0,
		FString::Printf(TEXT("the remote input channel: the owner held data in %d of %d samples, expected none; the observer held %d frames, expected some"), OwnerRemoteSamples, Log.GetNumSamples(), ObserverRemoteFrames));

	const int32 ObserverOwnerSamples = Log.Get(ObserverWorld, ENetPhysPawnChannel::LegacyOwnerInputs).NumSamplesWithData + Log.Get(ObserverWorld, ENetPhysPawnChannel::OwnerInputCollection).NumSamplesWithData;
	/** The payload owner channel is also what the owner fills for its own call, so only the legacy one shows what the owner received. */
	const FChannelComparison OwnerAltered = Compare(Log.Get(OwnerWorld, ENetPhysPawnChannel::LegacyOwnerInputs), Log.Get(ServerWorld, ENetPhysPawnChannel::LegacyOwnerInputs));
	CheckNumbered(CaseId, 2, ObserverOwnerSamples == 0 && (bPayload || OwnerAltered.IsClean()),
		FString::Printf(TEXT("the owner input channel: the observer held data in %d of %d samples, expected none; the owner's legacy channel holds %s, expected nothing the server did not hold"), ObserverOwnerSamples, Log.GetNumSamples(), *DescribeComparison(OwnerAltered)));

	/** Measured 84 frames; the floor is that over 1.5. */
	const int32 MinStateFrames = 56;
	const FChannelComparison OwnerStates = Compare(Log.Get(OwnerWorld, Channels.States), Log.Get(ServerWorld, Channels.States));
	const FChannelComparison ObserverStates = Compare(Log.Get(ObserverWorld, Channels.States), Log.Get(ServerWorld, Channels.States));
	LogValue(TEXT("OwnerStateFrames"), OwnerStates.NumFrames);
	LogValue(TEXT("ObserverStateFrames"), ObserverStates.NumFrames);
	CheckNumbered(CaseId, 3, OwnerStates.IsClean() && ObserverStates.IsClean() && OwnerStates.NumFrames >= MinStateFrames && ObserverStates.NumFrames >= MinStateFrames,
		FString::Printf(TEXT("the state channel reaches every client: the owner holds %s; the observer holds %s; expected at least %d frames each"), *DescribeComparison(OwnerStates), *DescribeComparison(ObserverStates), MinStateFrames));

	/** Not judged: the number of inputs per call the server asks of the owner goes to the owner alone. */
	LogValue(TEXT("ServerInputsPerCall"), Host.GetPawnTransportStatus(Pawn, ServerWorld).InputsToNetworkOwner);
	LogValue(TEXT("OwnerInputsPerCall"), Host.GetPawnTransportStatus(Pawn, OwnerWorld).InputsToNetworkOwner);
	LogValue(TEXT("ObserverInputsPerCall"), Host.GetPawnTransportStatus(Pawn, ObserverWorld).InputsToNetworkOwner);

	RecorderHash.Add(ServerAlteredFrames);
	RecorderHash.Add(OwnerAlteredFrames);
	RecorderHash.Add(OwnerRemoteSamples);
	RecorderHash.Add(ObserverOwnerSamples);
	AddToHash(RecorderHash, OwnerStates);
	AddToHash(RecorderHash, ObserverStates);
}

void FNetPhysFlowTransportSpec::RunUnreliableFlowOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::NpcRows;
	using namespace UE::NetPhysics::Tests::TransportRows;
	using namespace UE::NetPhysics::Tests::Private::FlowTransport;

	/** Set before the pawn exists: the game thread half of the component reads the switch once, when it initializes. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ FString(UnreliableFlowCVar), TEXT("0") });
	if (!SetUpWorlds(Options))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Model = Model;
	FTransportLog Log;
	const FNetPhysBodyId Pawn = SpawnPawnAndSample(*this, Params, Log);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 NumFrames = 60;
	TickWithUniqueInput(Fixture, Pawn, OwnerWorld, NumFrames, Log);

	int32 NumSamplesWithData = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		for (int32 ChannelIndex = 0; ChannelIndex < NumChannels; ++ChannelIndex)
		{
			NumSamplesWithData += Log.Get(WorldIndex, static_cast<ENetPhysPawnChannel>(ChannelIndex)).NumSamplesWithData;
		}
	}
	CheckNumbered(CaseId, 1, NumSamplesWithData == 0, FString::Printf(TEXT("with the unreliable flow off the channels of the component held data in %d samples over %d samples, 3 worlds and %d channels, expected none"), NumSamplesWithData, Log.GetNumSamples(), NumChannels));

	/** What a consumer gets without a flow: nothing that was received. */
	int32 NumReceivedRows = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Pawn, WorldIndex);
		for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
		{
			NumReceivedRows += (IsDataCallback(Rows[RowIndex].Kind) && (Rows[RowIndex].Flags & 1) != 0) ? 1 : 0;
		}
	}
	const int32 OwnerBuiltInputs = Count(Host.GetPawnCallbackRows(Pawn, OwnerWorld), ENetPhysPawnCallback::BuildInput, EStep::Forward);
	LogValue(TEXT("OwnerBuiltInputs"), OwnerBuiltInputs);
	CheckNumbered(CaseId, 2, NumReceivedRows == 0 && OwnerBuiltInputs >= NumFrames,
		FString::Printf(TEXT("the consumers were handed received data in %d callbacks over 3 worlds, expected none, while the owner built %d inputs, expected at least %d"), NumReceivedRows, OwnerBuiltInputs, NumFrames));

	RecorderHash.Add(NumSamplesWithData);
	RecorderHash.Add(NumReceivedRows);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
