// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePredictsReplication.h"

#if WITH_ENGINE

#include "Algo/AllOf.h"
#include "Algo/Sort.h"
#include "Engine/NetConnection.h"
#include "Engine/NetDriver.h"
#include "GameFramework/PlayerController.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "VerseNativeCVars.h"
#include "VersePredictsFieldCompression.h"
#include "VersePredictsFieldLayout.h"
#include "VersePredictsLogging.h"
#include "VersePredictsModuleHooks.h"
#include "VersePredictsSerialization.h"
#include "VersePredictsTestHooks.h"
#include "VersePredictsTransport.h"
#include "VerseVM/VVMVerseClass.h"

using FRepContext = VersePredictsNet::FReplicationContext;
using VersePredictsNet::EFieldRecordFlags;
using VersePredictsNet::FFieldRecordEntry;


namespace UE::VersePredicts::Private
{
	/** Cell, serial, sequence number, flags and field count. */
	constexpr int32 FieldRecordOverheadBytes = sizeof(uint64) + sizeof(uint32) + sizeof(uint32) + sizeof(uint8) + sizeof(uint16);
	/** A record's own server frame and part index. */
	constexpr int32 FieldRecordOwnFrameBytes = sizeof(uint64) + sizeof(uint8);
	/** Longest an incomplete object's records wait for the resend or full record that makes them whole; past it they apply without a server frame. */
	constexpr double MaxHeldRecordSeconds = 1.0;
	constexpr int32 FieldEntryOverheadBytes = sizeof(uint16) + sizeof(uint32);
	/** Fewest bytes of a value a part starts on, unless the whole rest fits: a smaller slice costs more in record overhead than it carries. */
	constexpr int32 MinValueSliceBytes = 64;
	constexpr int32 MaxInFlightHeadBeforeCompact = 256;

	static const VersePredictsNet::FClassFieldLayout* FindServerWireLayout(UObject* Object)
	{
		const UVerseClass* VerseClass = Object ? Cast<UVerseClass>(Object->GetClass()) : nullptr;
		return VerseClass ? &VersePredictsNet::GetServerWireFieldLayout(*VerseClass) : nullptr;
	}
}

void FVersePredictsReplication::FFieldLane::MarkFieldDirty(FVersePredictsID ObjectCellID, uint32 FieldIndex)
{
	FFieldLaneObject& Object = Objects.FindOrAdd(ObjectCellID);
	if (static_cast<uint32>(Object.DirtyFields.Num()) <= FieldIndex)
	{
		Object.DirtyFields.SetNum(FieldIndex + 1, false);
	}
	Object.DirtyFields[FieldIndex] = true;
	if (!Object.bInSendOrder)
	{
		Object.bInSendOrder = true;
		SendOrder.Add(ObjectCellID);
	}
}

FVersePredictsReplication::FClientInfo* FVersePredictsReplication::FindStreamClient(FVersePredictsNode Node)
{
	FClientInfo* Client = AllClients.Find(Node);
	return (Client && Client->bUsesStreams) ? Client : nullptr;
}

FVersePredictsReplication::FStreamConnection* FVersePredictsReplication::FindStreamConnection(const FClientInfo& Client)
{
	return Client.bUsesStreams ? StreamConnections.Find(Client.ParentConnectionId) : nullptr;
}

FVersePredictsReplication::FFieldLane* FVersePredictsReplication::FindFieldLane(const FClientInfo& Client)
{
	FStreamConnection* Connection = FindStreamConnection(Client);
	return (Connection && Connection->Lead.Value != FVersePredictsNode::InvalidID) ? &Connection->Lane : nullptr;
}

void FVersePredictsReplication::ServerAssignStreamLeads()
{
	for (TPair<uint32, FStreamConnection>& Entry : StreamConnections)
	{
		FStreamConnection& Connection = Entry.Value;
		if (Connection.Nodes.Contains(Connection.Lead))
		{
			continue;
		}
		// A player that joined the shared state is dirty where the other joined players are, so its payloads can carry theirs; one still on
		// its own payloads would send this pass's changes to itself only.
		const bool bHadLead = Connection.Lead.Value != FVersePredictsNode::InvalidID;
		Connection.Lead = FVersePredictsNode{FVersePredictsNode::InvalidID};
		for (int32 Preference = 0; Preference < 3 && Connection.Lead.Value == FVersePredictsNode::InvalidID; ++Preference)
		{
			for (const FVersePredictsNode Node : Connection.Nodes)
			{
				const FClientInfo* Client = AllClients.Find(Node);
				const bool bReady = Client && Client->State > FClientInfo::EState::WaitForConnection;
				const bool bPreferred = Preference == 0 ? (bReady && Client->bJoinedSharedStreamState) : Preference == 1 ? (bReady && Client->bSentOwnStreamState) : bReady;
				if (bPreferred && Connection.Lead.Value == FVersePredictsNode::InvalidID)
				{
					Connection.Lead = Node;
					Connection.Lane.NodeID = Node.Value;
				}
			}
		}

		// A full record requested since the last pass was marked dirty for the lead that left.
		if (bHadLead && Connection.Lead.Value != FVersePredictsNode::InvalidID)
		{
			for (const TPair<FVersePredictsID, FFieldLaneObject>& Object : Connection.Lane.Objects)
			{
				if (Object.Value.bFullRequested)
				{
					PredictsHooks::ServerMarkAllFieldsDirty(Connection.Lead, Object.Key);
				}
			}
		}
	}
}

bool FVersePredictsReplication::IsStreamFollower(FVersePredictsNode Node, const FClientInfo& Client)
{
	const FStreamConnection* Connection = FindStreamConnection(Client);
	return Connection && Connection->Lead.Value != FVersePredictsNode::InvalidID && Connection->Lead != Node && Client.bJoinedSharedStreamState;
}

void FVersePredictsReplication::ServerMatchFollowersToLeads(FRepContext& RepContext)
{
	for (TPair<uint32, FStreamConnection>& Entry : StreamConnections)
	{
		const FStreamConnection& Connection = Entry.Value;
		for (const FVersePredictsNode Node : Connection.Nodes)
		{
			const FClientInfo* Client = AllClients.Find(Node);
			if (Client && IsStreamFollower(Node, *Client))
			{
				RepContext.DirtyCells->CopyNode(Connection.Lead, Node);
				RepContext.NetRelevancyState->CopyPendingChanges(Connection.Lead, Node);
			}
		}
	}
}

void FVersePredictsReplication::ServerForgetStreamNode(FVersePredictsNode Node)
{
	for (auto It = StreamConnections.CreateIterator(); It; ++It)
	{
		FStreamConnection& Connection = It.Value();
		if (Connection.Nodes.Remove(Node) == 0)
		{
			continue;
		}
		if (Connection.Nodes.IsEmpty())
		{
			// Streams nobody uses would still send their backlog, and keep a re-armed player from opening new ones.
			UNetConnection* NetConnection = Connection.NetConnection.Get();
			IVersePredictsStreamTransport* Transport = UE::VersePredicts::GetStreamTransport();
			if (NetConnection && Transport && NetConnection->GetConnectionState() != USOCK_Closed)
			{
				Transport->ServerCloseStreams(*NetConnection);
			}
			It.RemoveCurrent();
		}
	}
	if (StreamConnections.IsEmpty())
	{
		FieldPacketWriterBuffers.Trim();
	}
}

double FVersePredictsReplication::ServerGetFieldLagSeconds(const FFieldLane& Lane, double NowSeconds)
{
	double OldestSeconds = NowSeconds;
	for (const FVersePredictsID ObjectCellID : Lane.SendOrder)
	{
		const FFieldLaneObject* Object = Lane.Objects.Find(ObjectCellID);
		if (!Object)
		{
			continue;
		}
		if (Object->Group.IsActive() && Object->Group.QueuedAtSeconds > 0.0)
		{
			OldestSeconds = FMath::Min(OldestSeconds, Object->Group.QueuedAtSeconds);
		}
		if (Object->DirtySinceSeconds > 0.0)
		{
			OldestSeconds = FMath::Min(OldestSeconds, Object->DirtySinceSeconds);
		}
		for (const FFieldLaneGroup& Frame : Object->QueuedFrames)
		{
			if (Frame.QueuedAtSeconds > 0.0)
			{
				OldestSeconds = FMath::Min(OldestSeconds, Frame.QueuedAtSeconds);
				break;
			}
		}
	}
	return NowSeconds - OldestSeconds;
}

bool FVersePredictsReplication::CanNetBreakerCutOff(const UWorld* World)
{
	return Verse::GPredictsNetBreakerMode >= 2 && Verse::GPredictsCircuitBreakerCutOffServerData && !PredictsHooks::IsVkEditWorld(World);
}

bool FVersePredictsReplication::ServerSampleStreamConnection(FStreamConnection& Connection, double NowSeconds)
{
	using namespace UE::VersePredicts::Private;

	UNetConnection* NetConnection = Connection.NetConnection.Get();
	IVersePredictsStreamTransport* Transport = UE::VersePredicts::GetStreamTransport();
	if (!NetConnection || !Transport || Connection.NetBreaker.IsTripped() || NowSeconds < Connection.NextHealthSampleSeconds)
	{
		return false;
	}
	const FNetBreakerParams Params = FNetBreakerParams::FromConsoleVariables();
	Connection.NextHealthSampleSeconds = NowSeconds + Params.SampleSeconds;

	IVersePredictsStreamTransport::FStreamsHealth Health;
	if (!Transport->ServerGetStreamsHealth(*NetConnection, Health))
	{
		return false;
	}

	FNetBreakerSample Sample;
	Sample.NowSeconds = NowSeconds;
	Sample.bAllHadInitialSync = !Connection.Nodes.IsEmpty() && Algo::AllOf(Connection.Nodes, [this](FVersePredictsNode Node)
	{
		const FClientInfo* Client = AllClients.Find(Node);
		return Client && Client->State == FClientInfo::EState::HadInitialSync;
	});
	Sample.DefinitionsBacklogBytes = Health.DefinitionsQueuedBytes;
	Sample.DefinitionsMaxEnqueuedBytes = Connection.DefinitionsMaxEnqueuedBytes;
	Sample.FieldLagSeconds = ServerGetFieldLagSeconds(Connection.Lane, NowSeconds);
	Sample.SendBytesPerSecond = Health.SendBytesPerSecond;
	Sample.MinSendBytesPerSecond = Health.MinSendBytesPerSecond;
	Sample.RoundTripSeconds = Health.RoundTripSeconds;
	Sample.PacketLossRatio = Health.PacketLossRatio;
	Sample.bHasCongestionVerdict = Health.bHasCongestionVerdict;
	Sample.bCongested = Health.bCongested;

	const ENetBreakerResult Result = Connection.NetBreaker.AddSample(Sample, Params);
	if (Result != ENetBreakerResult::Tripped && Result != ENetBreakerResult::TrippedHardLimit)
	{
		return false;
	}

	const UNetDriver* Driver = NetConnection->GetDriver();
	const bool bCutsOff = CanNetBreakerCutOff(Driver ? Driver->GetWorld() : nullptr);
	UE_LOGF(LogVersePredicts, Warning, "%ls can't carry its <predicts> data streams (%s): definitions backlog %lld bytes (%.1f s to drain), field lag %.2f s, send rate %.0f B/s (floor %.0f), round trip %.0f ms (lowest %.0f ms)%s.%s",
		*NetConnection->Describe(), Result == ENetBreakerResult::TrippedHardLimit ? "backlog limit" : "sustained overload",
		Sample.DefinitionsBacklogBytes, FMath::Min(FPredictsNetBreaker::GetBacklogDrainSeconds(Sample), 9999.0), Sample.FieldLagSeconds,
		Sample.SendBytesPerSecond, Sample.MinSendBytesPerSecond, Sample.RoundTripSeconds * 1000.0, Connection.NetBreaker.GetLowestRoundTripSeconds() * 1000.0,
		Sample.bHasCongestionVerdict ? (Sample.bCongested ? ", route congested" : ", route not congested") : "",
		bCutsOff ? "" : " Only logged: Verse.Predicts.NetBreaker.Mode, Verse.Predicts.CircuitBreaker.CutOffServerData or a vkedit session keeps <predicts> on.");
	if (!bCutsOff)
	{
		Connection.NetBreaker.KeepWatching();
	}
	return bCutsOff;
}

void FVersePredictsReplication::ServerQueueOverloadCutOff(uint32 ParentConnectionId, FStreamConnection& Connection, EClientCircuitBreakerTripReason Reason)
{
	Connection.NetBreaker.MarkTripped();
	bool bCutsAnyone = false;
	for (const FVersePredictsNode Node : Connection.Nodes)
	{
		FClientInfo* Client = AllClients.Find(Node);
		if (Client && Client->State != FClientInfo::EState::CutOff && !Client->bCutOffPending)
		{
			Client->bCutOffPending = true;
			Client->CutOffReason = Reason;
			PendingCutOffs.Add(Node);
			bCutsAnyone = true;
		}
	}
	if (!bCutsAnyone)
	{
		return;
	}

	FOverloadedConnection& Overloaded = OverloadedConnections.FindOrAdd(ParentConnectionId);
	if (Overloaded.NetConnection.Get() != Connection.NetConnection.Get())
	{
		Overloaded = FOverloadedConnection{};
		Overloaded.NetConnection = Connection.NetConnection;
	}
	Overloaded.Reason = Reason;
	Overloaded.Health.Reset(Connection.NetBreaker.GetRoundTripBaseline());
	if (Reason == EClientCircuitBreakerTripReason::InitialSyncOverflow)
	{
		++Overloaded.NumInitialSyncOverflows;
		++Stats.NumInitialSyncOverflows;
	}
	else
	{
		++Overloaded.NumTrips;
		++Stats.NumNetworkTrips;
	}
}

void FVersePredictsReplication::ServerApplyPendingCutOffs()
{
	const TArray<FVersePredictsNode> Nodes = MoveTemp(PendingCutOffs);
	PendingCutOffs.Reset();
	for (const FVersePredictsNode Node : Nodes)
	{
		const FClientInfo* Client = AllClients.Find(Node);
		ServerCutOffClient(Node, Client ? Client->CutOffReason : EClientCircuitBreakerTripReason::ConnectionOverload);
	}
}

void FVersePredictsReplication::ServerTickConnections(UWorld* World)
{
	auto DriverOf = [World](const UNetConnection* NetConnection) -> const UNetDriver*
	{
		const UNetDriver* Driver = NetConnection ? NetConnection->GetDriver() : nullptr;
		return (Driver && Driver->GetWorld() == World) ? Driver : nullptr;
	};

	TArray<uint32, TInlineAllocator<2>> TrippedConnectionIds;
	if (Verse::GPredictsNetBreakerMode > 0)
	{
		for (TPair<uint32, FStreamConnection>& Entry : StreamConnections)
		{
			const UNetDriver* Driver = DriverOf(Entry.Value.NetConnection.Get());
			if (Driver && ServerSampleStreamConnection(Entry.Value, Driver->GetElapsedTime()))
			{
				TrippedConnectionIds.Add(Entry.Key);
			}
		}
	}
	for (const uint32 ParentConnectionId : TrippedConnectionIds)
	{
		if (FStreamConnection* Connection = StreamConnections.Find(ParentConnectionId))
		{
			ServerQueueOverloadCutOff(ParentConnectionId, *Connection, EClientCircuitBreakerTripReason::ConnectionOverload);
		}
	}

	const UE::VersePredicts::Private::FNetBreakerParams Params = UE::VersePredicts::Private::FNetBreakerParams::FromConsoleVariables();
	for (auto It = OverloadedConnections.CreateIterator(); It; ++It)
	{
		FOverloadedConnection& Overloaded = It.Value();
		UNetConnection* NetConnection = Overloaded.NetConnection.Get();
		if (!NetConnection || NetConnection->GetConnectionState() == USOCK_Closed)
		{
			It.RemoveCurrent();
			continue;
		}
		const UNetDriver* Driver = DriverOf(NetConnection);
		if (!Driver)
		{
			continue;
		}
		const double NowSeconds = Driver->GetElapsedTime();
		if (StreamConnections.Contains(It.Key()))
		{
			Overloaded.Health.SkipTo(NowSeconds);
			continue;
		}
		// The rest of the connection's traffic alone shows whether a resync would fit.
		Overloaded.Health.AddSample(NowSeconds, NetConnection->AvgLag, NetConnection->GetOutLossPercentage().GetAvgLossPercentage(), NetConnection->IsNetReady(), Params);
	}

	// Before the re-arms, so none joins streams whose cut-off is still pending.
	ServerApplyPendingCutOffs();
	for (TPair<FVersePredictsNode, FClientInfo>& Entry : AllClients)
	{
		if (Entry.Value.bRearmRequested && Entry.Value.IsValid())
		{
			ServerTryRearm(Entry.Key, Entry.Value);
		}
	}
}

void FVersePredictsReplication::ServerWriteObjectsWithHeader(FClientInfo& Client, FRepContext& RepContext, UE::Net::FNetBitArray& OutObjectsWithHeader, FArchive& Writer)
{
	FFieldLane& Lane = *FindFieldLane(Client);
	const FVersePredictsNode LaneNode{Lane.NodeID};
	const bool bFollowerJoining = LaneNode != RepContext.ClientNode;
	const int32 ClientIdx = RepContext.ClientNode.Value;
	const UE::Net::FNetBitArray* Headers = RepContext.Sendable[ClientIdx][static_cast<int32>(EPredictsKind::ObjectHeader)];

	TArray<TPair<uint64, uint32>> ObjectBases;
	if (Headers)
	{
		OutObjectsWithHeader.SetNumBits(Headers->GetNumBits());
		OutObjectsWithHeader.ClearAllBits();
		Headers->ForAllSetBits([&RepContext, &Lane, &OutObjectsWithHeader, &ObjectBases, LaneNode, bFollowerJoining](uint32 Slot)
		{
			const FVersePredictsID ObjectCellID = RepContext.Cells->IDAt(EPredictsKind::Object, Slot);
			UObject* Object = RepContext.FindObjectWithID(ObjectCellID);
			const UVerseClass* VerseClass = Object ? Cast<UVerseClass>(Object->GetClass()) : nullptr;
			if (VerseClass)
			{
				const VersePredictsNet::FClassFieldLayout& Layout = VersePredictsNet::GetClassFieldLayout(*VerseClass);
				for (const FAnsiString& VarKey : Layout.FullStateFieldNames())
				{
					RepContext.DirtyCells->MarkFieldDirty(ObjectCellID, VarKey, LaneNode);
				}
				if (Layout.NumFullStateFields > 0)
				{
					OutObjectsWithHeader.SetBit(Slot);
				}
			}

			// Records written before this payload are older than the state it carries.
			uint32 BaseSeq = 0;
			if (FFieldLaneObject* LaneObject = Lane.Objects.Find(ObjectCellID))
			{
				BaseSeq = LaneObject->NextSeq - 1;
				LaneObject->ResyncSeq = LaneObject->NextSeq;
				LaneObject->ClearDirtyFields();
				LaneObject->Group = FFieldLaneGroup{};
				LaneObject->QueuedFrames.Reset();
				LaneObject->bFullRequested = bFollowerJoining;
				LaneObject->bFullHarvested = false;
				if (LaneObject->bInSendOrder)
				{
					LaneObject->bInSendOrder = false;
					Lane.SendOrder.RemoveSingle(ObjectCellID);
				}
			}
			ObjectBases.Add({ObjectCellID.Value, BaseSeq});
		});
	}

	uint32 FieldSerial = Lane.NextSerial++;
	uint32 NumObjectBases = static_cast<uint32>(ObjectBases.Num());
	Writer << FieldSerial;
	Writer << NumObjectBases;
	for (TPair<uint64, uint32>& ObjectBase : ObjectBases)
	{
		Writer << ObjectBase.Key;
		Writer << ObjectBase.Value;
	}
}

void FVersePredictsReplication::ServerHarvestFieldLane(FClientInfo& Client, FRepContext& RepContext, TSet<TPair<FVersePredictsID, uint32>>& OutToEncode)
{
	using namespace UE::VersePredicts::Private;

	FFieldLane& Lane = *FindFieldLane(Client);
	for (const FVersePredictsID ObjectCellID : Lane.ObjectsNeedingFullRecord)
	{
		if (FFieldLaneObject* Object = Lane.Objects.Find(ObjectCellID))
		{
			ServerRequestFullRecord(Lane, ObjectCellID, *Object);
		}
	}
	Lane.ObjectsNeedingFullRecord.Reset();

	// A skipped pass leaves this client's changes dirty, so the next pass harvests and sends them merged with its own.
	FFieldLane& SkipLane = Lane;
	const uint32 PassIndex = SkipLane.PassIndex++;
	const int32 SkipPeriod = Verse::GPredictsFieldLaneDebugSkipPassPeriod;
	const int32 SkipCount = FMath::Clamp(Verse::GPredictsFieldLaneDebugSkipPassCount, 0, FMath::Max(SkipPeriod - 1, 0));
	const float SkipChance = Verse::GPredictsFieldLaneDebugSkipPassChance;
	SkipLane.bSkippingPass = (SkipPeriod > 0 && static_cast<int32>(PassIndex % static_cast<uint32>(SkipPeriod)) >= SkipPeriod - SkipCount)
		|| (SkipChance > 0.0f && SkipLane.SkipPassRandom.FRand() < SkipChance);
	if (SkipLane.bSkippingPass)
	{
		return;
	}

	if (const APlayerController* Player = Client.Player.Get())
	{
		Lane.ServerFrame = VersePredictsNet::GetServerFrameStamp(Player->GetWorld());
	}

	const int32 ClientIdx = RepContext.ClientNode.Value;
	if (const VersePredictsNet::FNetRelevancyState* Relevancy = RepContext.NetRelevancyState)
	{
		// An object relevant to the client again arrives whole with its header on the definitions stream.
		for (int32 OrderIndex = 0; OrderIndex < Lane.SendOrder.Num();)
		{
			const uint32 Slot = Lane.SendOrder[OrderIndex].Seq();
			if (!Relevancy->IsInitialized(ClientIdx, Slot) || Relevancy->IsRelevant(ClientIdx, Slot))
			{
				++OrderIndex;
				continue;
			}
			if (FFieldLaneObject* Object = Lane.Objects.Find(Lane.SendOrder[OrderIndex]))
			{
				Object->ClearDirtyFields();
				Object->Group = FFieldLaneGroup{};
				Object->QueuedFrames.Reset();
				Object->bFullRequested = false;
				Object->bFullHarvested = false;
				Object->bInSendOrder = false;
			}
			Lane.SendOrder.RemoveAt(OrderIndex);
		}
	}

	const int32 ObjectKind = static_cast<int32>(EPredictsKind::Object);
	const UE::Net::FNetBitArray* SendableObjects = RepContext.Sendable[ClientIdx][ObjectKind];
	if (!SendableObjects)
	{
		return;
	}

	VersePredictsNet::FDirtyCells& DirtyCells = *RepContext.DirtyCells;
	SendableObjects->ForAllSetBits([&DirtyCells, &RepContext, &Lane, &OutToEncode, ClientIdx, ObjectKind](uint32 Slot)
	{
		DirtyCells.DirtyBits[ClientIdx][ObjectKind].ClearBit(Slot);
		const FVersePredictsID ObjectCellID = RepContext.Cells->IDAt(EPredictsKind::Object, Slot);
		TMap<FAnsiString, VersePredictsNet::FNodeSet>* Fields = DirtyCells.DirtyFields.Find(ObjectCellID);
		const VersePredictsNet::FClassFieldLayout* Layout = FindServerWireLayout(RepContext.FindObjectWithID(ObjectCellID));
		if (!Fields || !Layout)
		{
			return;
		}

		bool bHarvestedAny = false;
		for (auto& [VarKey, Nodes] : *Fields)
		{
			if (!Nodes.Remove(RepContext.ClientNode))
			{
				continue;
			}
			const uint32 FieldIndex = Layout->FindIndex(VarKey);
			if (!ensureMsgf(FieldIndex != VersePredictsNet::FClassFieldLayout::InvalidIndex, TEXT("%s.%hs has no field-lane index; not replicated"), *DebugStr(ObjectCellID), *VarKey))
			{
				continue;
			}
			Lane.MarkFieldDirty(ObjectCellID, FieldIndex);
			OutToEncode.Add({ObjectCellID, FieldIndex});
			bHarvestedAny = true;
		}

		FFieldLaneObject* Object = bHarvestedAny ? Lane.Objects.Find(ObjectCellID) : nullptr;
		if (Object && Object->bFullRequested)
		{
			Object->bFullRequested = false;
			Object->bFullHarvested = true;
		}
	});
}

void FVersePredictsReplication::ServerEncodeFieldValues(FRepContext& RepContext, const TSet<TPair<FVersePredictsID, uint32>>& ToEncode)
{
	using namespace UE::VersePredicts::Private;

	FArchive* SavedAr = RepContext.Ar;
	ON_SCOPE_EXIT
	{
		RepContext.Ar = SavedAr;
	};

	for (const TPair<FVersePredictsID, uint32>& Field : ToEncode)
	{
		const VersePredictsNet::FClassFieldLayout* Layout = FindServerWireLayout(RepContext.FindObjectWithID(Field.Key));
		const FAnsiString* VarKey = Layout ? Layout->FindName(Field.Value) : nullptr;
		if (!VarKey)
		{
			continue;
		}

		TArray<uint8>& Bytes = FieldValueCache.FindOrAdd(Field.Key).FindOrAdd(Field.Value);
		Bytes.Reset();
		FMemoryWriter Writer{Bytes};
		RepContext.Ar = &Writer;
		PredictsSaveFieldValue(Field.Key, *VarKey, RepContext);
	}
}

void FVersePredictsReplication::ServerForgetDeadFieldLaneCells(const TSet<FVersePredictsID>& DeadCells)
{
	for (const FVersePredictsID CellID : DeadCells)
	{
		if (CellID.Kind() != EPredictsKind::Object)
		{
			continue;
		}
		FieldValueCache.Remove(CellID);
		for (TPair<uint32, FStreamConnection>& Entry : StreamConnections)
		{
			FFieldLane& Lane = Entry.Value.Lane;
			if (Lane.Objects.Remove(CellID) > 0)
			{
				Lane.SendOrder.RemoveSingle(CellID);
			}
		}
	}
}

uint32 FVersePredictsReplication::ServerWriteFieldRecord(FFieldLane& Lane, FVersePredictsID ObjectCellID, uint32 Seq, EFieldRecordFlags Flags, uint64 ServerFrame, uint8 PartIndex, TConstArrayView<FFieldRecordEntry> Entries, FArchive& Writer, uint32 GivenSerial, uint32 SupersededSeq)
{
	uint64 CellValue = ObjectCellID.Value;
	uint32 Serial = GivenSerial != 0 ? GivenSerial : Lane.NextSerial++;
	uint8 RawFlags = static_cast<uint8>(Flags);
	uint16 NumFields = static_cast<uint16>(Entries.Num());
	Writer << CellValue;
	Writer << Serial;
	Writer << Seq;
	Writer << RawFlags;
	if (EnumHasAnyFlags(Flags, EFieldRecordFlags::OwnServerFrame))
	{
		Writer << ServerFrame;
		Writer << PartIndex;
	}
	if (EnumHasAnyFlags(Flags, EFieldRecordFlags::Resend))
	{
		Writer << SupersededSeq;
	}
	Writer << NumFields;
	for (const FFieldRecordEntry& Entry : Entries)
	{
		uint16 FieldIndex = Entry.Key;
		uint32 NumBytes = static_cast<uint32>(Entry.Value.Num());
		Writer << FieldIndex;
		Writer << NumBytes;
		Writer.Serialize(const_cast<uint8*>(Entry.Value.GetData()), Entry.Value.Num());
	}
	return Serial;
}

void FVersePredictsReplication::ServerSendOversizeFields(FClientInfo& Lead, FFieldLane& Lane)
{
	using namespace UE::VersePredicts::Private;

	const int32 MaxInlineBytes = Verse::GPredictsFieldLaneMaxInlineValueBytes;
	TArray64<uint8> Records;
	FMemoryWriter64 Writer{Records};
	for (int32 OrderIndex = 0; OrderIndex < Lane.SendOrder.Num();)
	{
		const FVersePredictsID ObjectCellID = Lane.SendOrder[OrderIndex];
		FFieldLaneObject* Object = Lane.Objects.Find(ObjectCellID);
		const TMap<uint32, TArray<uint8>>* Values = FieldValueCache.Find(ObjectCellID);
		if (!Object || !Values)
		{
			++OrderIndex;
			continue;
		}

		bool bHasOversize = false;
		for (TConstSetBitIterator<> It(Object->DirtyFields); It && !bHasOversize; ++It)
		{
			const TArray<uint8>* Bytes = Values->Find(It.GetIndex());
			bHasOversize = Bytes && Bytes->Num() > MaxInlineBytes;
		}
		if (!bHasOversize)
		{
			++OrderIndex;
			continue;
		}

		// The record takes the object's next sequence number now, so the changes of earlier passes not yet sent fold into it: a frame queued
		// before it would otherwise get a later number.
		TArray<TPair<uint16, TArray<uint8>>> RecordValues;
		bool bFull = Object->bFullHarvested;
		for (TConstSetBitIterator<> It(Object->DirtyFields); It; ++It)
		{
			if (const TArray<uint8>* Bytes = Values->Find(It.GetIndex()))
			{
				RecordValues.Emplace(static_cast<uint16>(It.GetIndex()), *Bytes);
			}
		}
		for (int32 FrameIndex = Object->QueuedFrames.Num() - 1; FrameIndex >= 0; --FrameIndex)
		{
			FFieldLaneGroup& Frame = Object->QueuedFrames[FrameIndex];
			if (Frame.ResendSerial != 0 || Frame.bOnReliableStream)
			{
				continue;
			}
			bFull |= Frame.bFull;
			for (TPair<uint16, TArray<uint8>>& Value : Frame.Values)
			{
				if (!RecordValues.ContainsByPredicate([&Value](const TPair<uint16, TArray<uint8>>& Newer) { return Newer.Key == Value.Key; }))
				{
					RecordValues.Add(MoveTemp(Value));
				}
			}
			Object->QueuedFrames.RemoveAt(FrameIndex);
		}

		FFieldLaneGroup Placeholder;
		Placeholder.Seq = Object->NextSeq++;
		Placeholder.Serial = Lane.NextSerial++;
		Placeholder.ServerFrame = Lane.ServerFrame;
		Placeholder.bFull = bFull;
		Placeholder.bOnReliableStream = true;
		if (bFull)
		{
			Object->ResyncSeq = Placeholder.Seq;
			Object->bFullHarvested = false;
		}
		TArray<FFieldRecordEntry, TInlineAllocator<8>> Entries;
		for (const TPair<uint16, TArray<uint8>>& Value : RecordValues)
		{
			Entries.Add({Value.Key, Value.Value});
			if (Object->FieldLastSeq.Num() <= Value.Key)
			{
				Object->FieldLastSeq.SetNumZeroed(Value.Key + 1);
			}
			Object->FieldLastSeq[Value.Key] = Placeholder.Seq;
		}

		EFieldRecordFlags Flags = EFieldRecordFlags::OwnServerFrame | EFieldRecordFlags::OnReliableStream;
		Flags |= bFull ? EFieldRecordFlags::Full : EFieldRecordFlags::None;
		ServerWriteFieldRecord(Lane, ObjectCellID, Placeholder.Seq, Flags, Placeholder.ServerFrame, 0, Entries, Writer, Placeholder.Serial);
		Object->ClearDirtyFields();

		int32 InsertIndex = 0;
		while (InsertIndex < Object->QueuedFrames.Num() && (Object->QueuedFrames[InsertIndex].ResendSerial != 0 || Object->QueuedFrames[InsertIndex].bOnReliableStream))
		{
			++InsertIndex;
		}
		Object->QueuedFrames.Insert(MoveTemp(Placeholder), InsertIndex);

		// A requested full record still goes out on the field stream, empty if need be: the client waits for its sequence number.
		if (Object->DirtyFields.Contains(true) || Object->bFullHarvested || Object->Group.IsActive() || !Object->QueuedFrames.IsEmpty())
		{
			++OrderIndex;
		}
		else
		{
			Object->bInSendOrder = false;
			Lane.SendOrder.RemoveAt(OrderIndex);
		}
	}

	if (!Records.IsEmpty())
	{
		uint64 EndOfRecords = 0;
		Writer << EndOfRecords;

		TArray64<uint8> Compressed;
		// The client holds what it decompresses until the field stream catches up: no more than the stream would have held raw.
		const bool bCompressed = Verse::GPredictsFieldLaneCompress && Records.Num() <= Verse::GPredictsDefinitionsMaxEnqueuedBytes && VersePredictsNet::CompressFieldPayload(Records, Compressed);
		VersePredictsNet::FDefinitionsPayloadHeader Header;
		Header.Kind = bCompressed ? VersePredictsNet::EDefinitionsPayloadKind::CompressedFields : VersePredictsNet::EDefinitionsPayloadKind::Fields;
		Header.bShared = 1;
		Header.NodeID = Lane.NodeID;
		TArray64<uint8> Framed;
		FMemoryWriter64 FramedWriter{Framed};
		FramedWriter << Header;
		TArray64<uint8>& Body = bCompressed ? Compressed : Records;
		FramedWriter.Serialize(Body.GetData(), Body.Num());
		ServerEnqueueDefinitionsOrClose(Lead, FVersePredictsNode{Lane.NodeID}, MoveTemp(Framed));
	}
}

void FVersePredictsReplication::ServerQueueFieldFrames(FFieldLane& Lane, double NowSeconds)
{
	const int32 MaxQueuedFrames = FMath::Max(Verse::GPredictsFieldLaneMaxQueuedFrames, 1);
	for (const FVersePredictsID ObjectCellID : Lane.SendOrder)
	{
		FFieldLaneObject* Object = Lane.Objects.Find(ObjectCellID);
		if (!Object || (!Object->DirtyFields.Contains(true) && !Object->bFullHarvested))
		{
			continue;
		}

		const TMap<uint32, TArray<uint8>>* Values = FieldValueCache.Find(ObjectCellID);
		FFieldLaneGroup Frame;
		Frame.ServerFrame = Lane.ServerFrame;
		Frame.bFull = Object->bFullHarvested;
		Frame.QueuedAtSeconds = NowSeconds;
		for (TConstSetBitIterator<> It(Object->DirtyFields); It; ++It)
		{
			if (const TArray<uint8>* Bytes = Values ? Values->Find(It.GetIndex()) : nullptr)
			{
				Frame.Values.Emplace(static_cast<uint16>(It.GetIndex()), *Bytes);
			}
		}
		Object->ClearDirtyFields();
		Object->bFullHarvested = false;
		if (Frame.Values.IsEmpty() && !Frame.bFull)
		{
			continue;
		}
		Frame.Serial = Lane.NextSerial++;
		Object->QueuedFrames.Add(MoveTemp(Frame));

		// Past the bound the oldest frame folds into the next, which keeps the newer value of every field both carry.
		int32 FirstFrame = 0;
		while (FirstFrame < Object->QueuedFrames.Num() && (Object->QueuedFrames[FirstFrame].ResendSerial != 0 || Object->QueuedFrames[FirstFrame].bOnReliableStream))
		{
			++FirstFrame;
		}
		while (Object->QueuedFrames.Num() - FirstFrame > MaxQueuedFrames)
		{
			FFieldLaneGroup Oldest = MoveTemp(Object->QueuedFrames[FirstFrame]);
			Object->QueuedFrames.RemoveAt(FirstFrame);
			FFieldLaneGroup& Next = Object->QueuedFrames[FirstFrame];
			Next.bFull |= Oldest.bFull;
			Next.QueuedAtSeconds = Oldest.QueuedAtSeconds;
			for (TPair<uint16, TArray<uint8>>& Value : Oldest.Values)
			{
				if (!Next.Values.ContainsByPredicate([&Value](const TPair<uint16, TArray<uint8>>& Newer) { return Newer.Key == Value.Key; }))
				{
					Next.Values.Add(MoveTemp(Value));
				}
			}
		}
	}
}

void FVersePredictsReplication::ServerStampCoalescedFieldChanges(FFieldLane& Lane, double NowSeconds)
{
	for (const FVersePredictsID ObjectCellID : Lane.SendOrder)
	{
		FFieldLaneObject* Object = Lane.Objects.Find(ObjectCellID);
		if (Object && Object->DirtySinceSeconds <= 0.0 && (Object->bFullHarvested || Object->DirtyFields.Contains(true)))
		{
			Object->DirtySinceSeconds = NowSeconds;
		}
	}
}

bool FVersePredictsReplication::ServerHasFieldData(uint32 ParentConnectionId) const
{
	const FStreamConnection* Connection = StreamConnections.Find(ParentConnectionId);
	return Connection && Connection->Lead.Value != FVersePredictsNode::InvalidID && !Connection->Lane.bSkippingPass
		&& (Connection->Lane.HasDirtyFields() || Connection->Lane.bEmptySectionDue);
}

int32 FVersePredictsReplication::ServerWriteFieldPacket(uint32 ParentConnectionId, int32 MaxBytes, TArray<uint8>& OutBytes)
{
	OutBytes.Reset();
	FStreamConnection* Connection = StreamConnections.Find(ParentConnectionId);
	if (!Connection || Connection->Lead.Value == FVersePredictsNode::InvalidID)
	{
		return 0;
	}

	FFieldLane& Lane = Connection->Lane;
	const bool bHasRecords = Lane.HasDirtyFields();
	if (Lane.bSkippingPass || (!bHasRecords && !Lane.bEmptySectionDue))
	{
		return 0;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(FVersePredictsReplication::ServerWriteFieldPacket);
	VersePredictsNet::FFieldPacketWriter Packet{FieldPacketWriterBuffers, OutBytes, MaxBytes, Verse::GPredictsFieldLaneCompress, Verse::CVarPredictsFieldLaneColumns.GetValueOnAnyThread()};
	if (!Packet.BeginSection(Lane.NodeID))
	{
		OutBytes.Reset();
		return 0;
	}

	if (!bHasRecords)
	{
		// A lost empty section is not sent again: the next one replaces it.
		Packet.EndEmptySection(Lane.ServerFrame, Connection->NumSectionsWithRecordsNotLost);
		Lane.bEmptySectionDue = false;
		Connection->InFlight.Add(FFieldSection{0, OutBytes.Num()});
		return 1;
	}

	const int32 NumRecords = ServerWriteLaneRecords(Lane, Packet);
	if (!Packet.EndSection())
	{
		return 0;
	}
	check(NumRecords > 0);
	// An empty section still due from an earlier pass is dropped: the lane has had records since.
	Lane.bEmptySectionDue = false;
	++Connection->NumSectionsWithRecordsNotLost;
	Connection->InFlight.Add(FFieldSection{NumRecords, OutBytes.Num()});
	return 1;
}

int32 FVersePredictsReplication::ServerWriteLaneRecords(FFieldLane& Lane, VersePredictsNet::FFieldPacketWriter& Packet)
{
	using namespace UE::VersePredicts::Private;

	int32 NumRecords = 0;
	// Queued frames of one object go one per packet: the client hands Cadence one state per object per packet.
	TSet<FVersePredictsID, DefaultKeyFuncs<FVersePredictsID>, TInlineSetAllocator<16>> FramesWrittenThisPacket;
	for (int32 OrderIndex = 0; OrderIndex < Lane.SendOrder.Num() && Packet.CanTakeMore();)
	{
		const FVersePredictsID ObjectCellID = Lane.SendOrder[OrderIndex];
		FFieldLaneObject* Object = Lane.Objects.Find(ObjectCellID);
		if (!Object)
		{
			Lane.SendOrder.RemoveAt(OrderIndex);
			continue;
		}

		if (!Object->Group.IsActive() && !Object->QueuedFrames.IsEmpty())
		{
			if (FramesWrittenThisPacket.Contains(ObjectCellID))
			{
				++OrderIndex;
				continue;
			}
			Object->Group = MoveTemp(Object->QueuedFrames[0]);
			Object->QueuedFrames.RemoveAt(0);
			if (Object->Group.ResendSerial == 0 && !Object->Group.bOnReliableStream)
			{
				Object->Group.Seq = Object->NextSeq++;
				if (Object->Group.bFull)
				{
					Object->ResyncSeq = Object->Group.Seq;
				}
				for (const TPair<uint16, TArray<uint8>>& Value : Object->Group.Values)
				{
					if (Object->FieldLastSeq.Num() <= Value.Key)
					{
						Object->FieldLastSeq.SetNumZeroed(Value.Key + 1);
					}
					Object->FieldLastSeq[Value.Key] = Object->Group.Seq;
				}
			}
			FramesWrittenThisPacket.Add(ObjectCellID);
		}

		if (!Object->Group.IsActive())
		{
			const TMap<uint32, TArray<uint8>>* Values = FieldValueCache.Find(ObjectCellID);
			TArray<FFieldRecordEntry, TInlineAllocator<8>> Entries;
			// Written from the dirty fields, a record carries the lane's server frame: every cached value is current as of it.
			constexpr int32 HeaderBytes = FieldRecordOverheadBytes + FieldRecordOwnFrameBytes;
			int32 RecordBytes = HeaderBytes;
			for (TConstSetBitIterator<> It(Object->DirtyFields); It; ++It)
			{
				if (const TArray<uint8>* Bytes = Values ? Values->Find(It.GetIndex()) : nullptr)
				{
					Entries.Add({static_cast<uint16>(It.GetIndex()), *Bytes});
					RecordBytes += FieldEntryOverheadBytes + Bytes->Num();
				}
			}
			if (Entries.IsEmpty() && !Object->bFullHarvested)
			{
				Object->ClearDirtyFields();
				Object->bInSendOrder = false;
				Lane.SendOrder.RemoveAt(OrderIndex);
				continue;
			}

			const bool bFull = Object->bFullHarvested;
			if (Packet.MightFit(RecordBytes))
			{
				const EFieldRecordFlags Flags = EFieldRecordFlags::OwnServerFrame | (bFull ? EFieldRecordFlags::Full : EFieldRecordFlags::None);
				ServerWriteFieldRecord(Lane, ObjectCellID, Object->NextSeq, Flags, Lane.ServerFrame, 0, Entries,
					Packet.BeginRecord(), Lane.NextSerial);
				if (Packet.TryCommitRecord(HeaderBytes, Entries))
				{
					const uint32 Seq = Object->NextSeq++;
					++Lane.NextSerial;
					Lane.InFlight.Add(FFieldLaneRecord{ObjectCellID, Seq});
					if (bFull)
					{
						Object->ResyncSeq = Seq;
						Object->bFullHarvested = false;
					}
					Object->ClearDirtyFields();
					Object->bInSendOrder = false;
					Lane.SendOrder.RemoveAt(OrderIndex);
					++NumRecords;
					continue;
				}
			}

			// An object's changes travel in one record: one that doesn't fit what's left waits for a packet of its own.
			if (NumRecords > 0)
			{
				++OrderIndex;
				continue;
			}

			FFieldLaneGroup& Group = Object->Group;
			Group.Seq = Object->NextSeq++;
			Group.Serial = Lane.NextSerial++;
			Group.ServerFrame = Lane.ServerFrame;
			Group.bFull = bFull;
			for (const FFieldRecordEntry& Entry : Entries)
			{
				Group.Values.Emplace(Entry.Key, TArray<uint8>(Entry.Value));
			}
			if (bFull)
			{
				Object->ResyncSeq = Group.Seq;
				Object->bFullHarvested = false;
			}
			Group.QueuedAtSeconds = Object->DirtySinceSeconds;
			Object->ClearDirtyFields();
		}

		FFieldLaneGroup& Group = Object->Group;
		const bool bFirstValueContinued = Group.NextValueOffset > 0;
		const int32 PartHeaderBytes = FieldRecordOverheadBytes + FieldRecordOwnFrameBytes + (Group.ResendSerial != 0 ? static_cast<int32>(sizeof(uint32)) : 0);
		const uint32 GroupSerial = Group.ResendSerial != 0 ? Group.ResendSerial : Group.Serial;
		uint32 WrittenSerial = GroupSerial;
		auto&& TryWritePart = [this, &Lane, &Packet, &Group, ObjectCellID, bFirstValueContinued, GroupSerial, PartHeaderBytes, &WrittenSerial](TConstArrayView<FFieldRecordEntry> PartEntries, bool bPartIsLast, bool bPartValueContinues)
		{
			EFieldRecordFlags Flags = EFieldRecordFlags::OwnServerFrame;
			Flags |= Group.bFull ? EFieldRecordFlags::Full : EFieldRecordFlags::None;
			Flags |= bPartIsLast ? EFieldRecordFlags::None : EFieldRecordFlags::MorePartsFollow;
			Flags |= Group.ResendSerial != 0 ? EFieldRecordFlags::Resend : EFieldRecordFlags::None;
			Flags |= bFirstValueContinued ? EFieldRecordFlags::FirstValueContinued : EFieldRecordFlags::None;
			Flags |= bPartValueContinues ? EFieldRecordFlags::LastValueContinues : EFieldRecordFlags::None;
			Flags |= Group.bOnReliableStream ? EFieldRecordFlags::OnReliableStream : EFieldRecordFlags::None;
			WrittenSerial = ServerWriteFieldRecord(Lane, ObjectCellID, Group.Seq, Flags, Group.ServerFrame, Group.NextPartIndex, PartEntries, Packet.BeginRecord(), GroupSerial, Group.SupersededSeq);
			return Packet.TryCommitRecord(PartHeaderBytes, PartEntries);
		};

		TArray<FFieldRecordEntry, TInlineAllocator<8>> Entries;
		int32 RecordBytes = PartHeaderBytes;
		for (int32 ValueIndex = Group.NextValue; ValueIndex < Group.Values.Num(); ++ValueIndex)
		{
			RecordBytes += FieldEntryOverheadBytes + Group.Values[ValueIndex].Value.Num() - (ValueIndex == Group.NextValue ? Group.NextValueOffset : 0);
		}
		bool bLastPart = true;
		int32 EndValue = Group.Values.Num();
		int32 EndOffset = 0;
		bool bCommitted = false;
		// Compressed, the rest of the record can go as one part where its raw bytes wouldn't fit.
		if (Packet.MightFit(RecordBytes))
		{
			for (int32 ValueIndex = Group.NextValue; ValueIndex < Group.Values.Num(); ++ValueIndex)
			{
				Entries.Add({Group.Values[ValueIndex].Key, MakeArrayView(Group.Values[ValueIndex].Value).RightChop(ValueIndex == Group.NextValue ? Group.NextValueOffset : 0)});
			}
			bCommitted = TryWritePart(Entries, /*bPartIsLast*/ true, /*bPartValueContinues*/ false);
		}
		if (!bCommitted)
		{
			const int32 BytesLeft = Packet.MakeRoom();
			Entries.Reset();
			RecordBytes = PartHeaderBytes;
			bool bLastValueContinues = false;
			EndValue = Group.NextValue;
			EndOffset = Group.NextValueOffset;
			for (; EndValue < Group.Values.Num(); ++EndValue, EndOffset = 0)
			{
				const TArray<uint8>& Bytes = Group.Values[EndValue].Value;
				const int32 Remaining = Bytes.Num() - EndOffset;
				const int32 Room = BytesLeft - RecordBytes - FieldEntryOverheadBytes;
				if (Remaining <= Room)
				{
					Entries.Add({Group.Values[EndValue].Key, MakeArrayView(Bytes).RightChop(EndOffset)});
					RecordBytes += FieldEntryOverheadBytes + Remaining;
					continue;
				}
				// The client takes a resend whole, so only a record's own parts split a value.
				if (Group.ResendSerial == 0 && Room >= FMath::Min(Remaining, MinValueSliceBytes))
				{
					Entries.Add({Group.Values[EndValue].Key, MakeArrayView(Bytes.GetData() + EndOffset, Room)});
					RecordBytes += FieldEntryOverheadBytes + Room;
					EndOffset += Room;
					bLastValueContinues = true;
				}
				break;
			}
			bLastPart = EndValue == Group.Values.Num();
			// The client takes a resend outside the record sequence, so it goes whole; one an empty packet can't hold falls back to a full record.
			if (Group.ResendSerial != 0 && !bLastPart)
			{
				if (NumRecords == 0)
				{
					Lane.ObjectsNeedingFullRecord.AddUnique(ObjectCellID);
					Group = FFieldLaneGroup{};
				}
				++OrderIndex;
				continue;
			}
			// A resend whose fields newer frames all carry still goes out empty: the client waits for its sequence number.
			if (Entries.IsEmpty() && (!Group.Values.IsEmpty() || RecordBytes > BytesLeft))
			{
				++OrderIndex;
				continue;
			}
			bCommitted = TryWritePart(Entries, bLastPart, bLastValueContinues);
			if (!ensureMsgf(bCommitted, TEXT("<predicts> field record part of %d bytes didn't fit the %d bytes the packet had room for"), RecordBytes, BytesLeft))
			{
				++OrderIndex;
				continue;
			}
		}

		const bool bWholeRecord = bLastPart && Group.NextPartIndex == 0;
		++Group.NextPartIndex;
		FFieldLaneRecord& Record = Lane.InFlight.Add_GetRef(FFieldLaneRecord{ObjectCellID, Group.Seq});
		if (bWholeRecord && !Group.bFull && !Verse::GPredictsFieldLaneCoalesceFrames)
		{
			Record.bResendable = true;
			Record.Serial = WrittenSerial;
			Record.ServerFrame = Group.ServerFrame;
			Record.SupersededSeq = Group.SupersededSeq;
			Record.bOnReliableStream = Group.bOnReliableStream;
			Record.Values = MoveTemp(Group.Values);
		}
		++NumRecords;
		FramesWrittenThisPacket.Add(ObjectCellID);
		Group.NextValue = EndValue;
		Group.NextValueOffset = EndOffset;
		if (!bLastPart)
		{
			++OrderIndex;
			continue;
		}

		Group = FFieldLaneGroup{};
		Lane.SendOrder.RemoveAt(OrderIndex);
		if (Object->DirtyFields.Contains(true) || !Object->QueuedFrames.IsEmpty())
		{
			Lane.SendOrder.Add(ObjectCellID);
		}
		else
		{
			Object->bInSendOrder = false;
		}
	}
	return NumRecords;
}

void FVersePredictsReplication::ServerOnFieldPacketDelivery(uint32 ParentConnectionId, int32 SectionCount, bool bLost)
{
	using namespace UE::VersePredicts::Private;
	check(IsInGameThread());

	FStreamConnection* Connection = StreamConnections.Find(ParentConnectionId);
	if (!Connection)
	{
		return;
	}

	const int32 EndIndex = FMath::Min(Connection->InFlightHead + SectionCount, Connection->InFlight.Num());
	for (int32 Index = Connection->InFlightHead; Index < EndIndex; ++Index)
	{
		const FFieldSection& Section = Connection->InFlight[Index];
		Stats.BytesSent += Section.Bytes;
		if (bLost && Section.RecordCount > 0)
		{
			--Connection->NumSectionsWithRecordsNotLost;
			// An empty section that is already due would leave ahead of the records sent again, with a count the client now matches.
			Connection->Lane.bEmptySectionDue = false;
		}
		ServerOnLaneDelivery(Connection->Lane, Section.RecordCount, bLost);
	}

	Connection->InFlightHead = EndIndex;
	if (Connection->InFlightHead == Connection->InFlight.Num())
	{
		Connection->InFlight.Reset();
		Connection->InFlightHead = 0;
	}
	else if (Connection->InFlightHead >= MaxInFlightHeadBeforeCompact)
	{
		Connection->InFlight.RemoveAt(0, Connection->InFlightHead, EAllowShrinking::No);
		Connection->InFlightHead = 0;
	}
}

void FVersePredictsReplication::ServerOnLaneDelivery(FFieldLane& Lane, int32 RecordCount, bool bLost)
{
	using namespace UE::VersePredicts::Private;

	const int32 EndIndex = FMath::Min(Lane.InFlightHead + RecordCount, Lane.InFlight.Num());
	for (int32 Index = Lane.InFlightHead; bLost && Index < EndIndex; ++Index)
	{
		FFieldLaneRecord& Record = Lane.InFlight[Index];
		FFieldLaneObject* Object = Lane.Objects.Find(Record.ObjectCellID);
		if (!Object)
		{
			continue;
		}

		// The parts still to come can't make the record whole without the lost one.
		if (Object->Group.Seq == Record.Seq)
		{
			Object->Group = FFieldLaneGroup{};
		}
		if (Record.Seq < Object->ResyncSeq || Object->bFullRequested || Object->bFullHarvested)
		{
			continue;
		}
		if (Record.bResendable)
		{
			ServerQueueResend(Lane, *Object, MoveTemp(Record));
			continue;
		}
		ServerRequestFullRecord(Lane, Record.ObjectCellID, *Object);
	}

	Lane.InFlightHead = EndIndex;
	if (Lane.InFlightHead == Lane.InFlight.Num())
	{
		Lane.InFlight.Reset();
		Lane.InFlightHead = 0;
	}
	else if (Lane.InFlightHead >= MaxInFlightHeadBeforeCompact)
	{
		Lane.InFlight.RemoveAt(0, Lane.InFlightHead, EAllowShrinking::No);
		Lane.InFlightHead = 0;
	}
}

void FVersePredictsReplication::ServerQueueResend(FFieldLane& Lane, FFieldLaneObject& Object, FFieldLaneRecord&& Record)
{
	FFieldLaneGroup Resend;
	Resend.Seq = Record.Seq;
	Resend.ServerFrame = Record.ServerFrame;
	Resend.ResendSerial = Record.Serial;
	Resend.SupersededSeq = Record.SupersededSeq;
	Resend.bOnReliableStream = Record.bOnReliableStream;
	Resend.Values = MoveTemp(Record.Values);
	Resend.Values.RemoveAll([&Object, &Record, &Resend](const TPair<uint16, TArray<uint8>>& Value)
	{
		const uint32 NewerSeq = Object.FieldLastSeq.IsValidIndex(Value.Key) ? Object.FieldLastSeq[Value.Key] : 0;
		if (NewerSeq <= Record.Seq)
		{
			return false;
		}
		Resend.SupersededSeq = FMath::Max(Resend.SupersededSeq, NewerSeq);
		return true;
	});

	int32 InsertIndex = 0;
	while (InsertIndex < Object.QueuedFrames.Num() && Object.QueuedFrames[InsertIndex].ResendSerial != 0 && Object.QueuedFrames[InsertIndex].Seq < Resend.Seq)
	{
		++InsertIndex;
	}
	Object.QueuedFrames.Insert(MoveTemp(Resend), InsertIndex);
	if (!Object.bInSendOrder)
	{
		Object.bInSendOrder = true;
		Lane.SendOrder.Add(Record.ObjectCellID);
	}
	MarkDirty();
}

void FVersePredictsReplication::ServerRequestFullRecord(FFieldLane& Lane, FVersePredictsID ObjectCellID, FFieldLaneObject& Object)
{
	Object.bFullRequested = true;
	PredictsHooks::ServerMarkAllFieldsDirty(FVersePredictsNode{Lane.NodeID}, ObjectCellID);
	MarkDirty();
}

void AVersePredictsClientConnection::ClientPruneRemovedObjectCells(double NowSeconds)
{
	constexpr double KeepSeconds = 30.0;
	if (NowSeconds < NextRemovedObjectCellsPruneSeconds)
	{
		return;
	}
	NextRemovedObjectCellsPruneSeconds = NowSeconds + KeepSeconds;
	for (TMap<FVersePredictsID, double>::TIterator It = RemovedObjectCells.CreateIterator(); It; ++It)
	{
		if (NowSeconds - It.Value() > KeepSeconds)
		{
			It.RemoveCurrent();
		}
	}
}

void AVersePredictsClientConnection::ClientReceiveFields(
	FArchive& Reader, bool bCountStats, bool bFromDefinitions, int64 WireBytes, uint64 EmptyPayloadServerFrame)
{
	if (!ShouldApplyServerData())
	{
		return;
	}

	FVersePredictsClientStats* CountedStats = bCountStats ? ClientStats : nullptr;
	if (CountedStats != nullptr)
	{
		CountedStats->BytesReceived += WireBytes;
	}
	ClientPruneRemovedObjectCells(FPlatformTime::Seconds());

	for (;;)
	{
		uint64 CellValue = 0;
		Reader << CellValue;
		if (Reader.IsError() || CellValue == 0)
		{
			break;
		}

		uint32 Serial = 0;
		uint32 Seq = 0;
		uint8 RawFlags = 0;
		uint16 NumFields = 0;
		Reader << Serial;
		Reader << Seq;
		Reader << RawFlags;
		const EFieldRecordFlags Flags = static_cast<EFieldRecordFlags>(RawFlags);
		uint64 ServerFrame = 0;
		uint8 PartIndex = 0;
		if (EnumHasAnyFlags(Flags, EFieldRecordFlags::OwnServerFrame))
		{
			Reader << ServerFrame;
			Reader << PartIndex;
		}
		uint32 SupersededSeq = 0;
		if (EnumHasAnyFlags(Flags, EFieldRecordFlags::Resend))
		{
			Reader << SupersededSeq;
		}
		Reader << NumFields;
		if (Reader.IsError())
		{
			break;
		}

		const FVersePredictsID ObjectCellID{CellValue};
		if (bFromDefinitions && EnumHasAnyFlags(Flags, EFieldRecordFlags::OnReliableStream))
		{
			FReliableRecord* Stashed = nullptr;
			if (!RemovedObjectCells.Contains(ObjectCellID))
			{
				Stashed = &ReliableRecords.FindOrAdd(ObjectCellID).Add(Seq, FReliableRecord{ServerFrame, Serial});
				uint32& LastReliableSeq = LastReliableSeqs.FindOrAdd(ObjectCellID);
				LastReliableSeq = FMath::Max(LastReliableSeq, Seq);
			}
			for (uint16 Field = 0; Field < NumFields && !Reader.IsError(); ++Field)
			{
				uint16 FieldIndex = 0;
				uint32 NumBytes = 0;
				Reader << FieldIndex;
				Reader << NumBytes;
				if (NumBytes > static_cast<uint32>(Reader.TotalSize() - Reader.Tell()))
				{
					Reader.SetError();
					break;
				}
				if (!Stashed)
				{
					Reader.Seek(Reader.Tell() + NumBytes);
					continue;
				}
				TArray<uint8>& Bytes = Stashed->Fields.Add(FieldIndex);
				Bytes.SetNumUninitialized(NumBytes);
				Reader.Serialize(Bytes.GetData(), NumBytes);
			}
			if (Stashed && !Reader.IsError())
			{
				// Merged now when the field-stream copy already arrived or was passed by a gap; otherwise when it arrives.
				const FPendingRecords* Pending = PendingRecords.Find(ObjectCellID);
				const FObjectSequence* Sequence = ObjectSequences.Find(ObjectCellID);
				if ((Pending && (Pending->AwaitingReliableSeqs.Contains(Seq) || Seq <= Pending->LastSeq)) || (Sequence && Seq <= Sequence->LastSeq))
				{
					ClientMergeReliableRecord(ObjectCellID, Seq);
				}
			}
			continue;
		}
		if (CountedStats != nullptr)
		{
			CountedStats->NumFullFieldRecordsReceived += EnumHasAnyFlags(Flags, EFieldRecordFlags::Full) && PartIndex == 0 ? 1 : 0;
			CountedStats->NumResentFieldRecordsReceived += EnumHasAnyFlags(Flags, EFieldRecordFlags::Resend) ? 1 : 0;
		}
		const bool bKeep = !RemovedObjectCells.Contains(ObjectCellID) && ClientMergeRecord(ObjectCellID, Seq, Flags, ServerFrame, PartIndex, SupersededSeq);
		FPendingRecords* Pending = bKeep ? PendingRecords.Find(ObjectCellID) : nullptr;
		const TMap<uint32, uint32>* ObjectAppliedSerials = AppliedFieldSerials.Find(ObjectCellID);
		auto StoreValue = [Pending, ObjectAppliedSerials, ServerFrame](uint16 FieldIndex, uint32 ValueSerial, TArray<uint8>&& Bytes)
		{
			// The definitions stream carries large values, so a value can arrive after a newer one sent on the field stream.
			const uint32* AppliedSerial = ObjectAppliedSerials ? ObjectAppliedSerials->Find(FieldIndex) : nullptr;
			const FPendingField* Existing = Pending->Fields.Find(FieldIndex);
			if ((AppliedSerial && *AppliedSerial > ValueSerial) || (Existing && Existing->Serial > ValueSerial))
			{
				return;
			}
			FPendingField& Value = Pending->Fields.FindOrAdd(FieldIndex);
			Value.ServerFrame = ServerFrame;
			Value.Serial = ValueSerial;
			Value.Bytes = MoveTemp(Bytes);
		};
		for (uint16 Field = 0; Field < NumFields && !Reader.IsError(); ++Field)
		{
			uint16 FieldIndex = 0;
			uint32 NumBytes = 0;
			Reader << FieldIndex;
			Reader << NumBytes;
			if (NumBytes > static_cast<uint32>(Reader.TotalSize() - Reader.Tell()))
			{
				Reader.SetError();
				break;
			}
			if (!Pending)
			{
				Reader.Seek(Reader.Tell() + NumBytes);
				continue;
			}

			const bool bContinuesValue = Field == 0 && EnumHasAnyFlags(Flags, EFieldRecordFlags::FirstValueContinued);
			const bool bValueContinues = Field == NumFields - 1 && EnumHasAnyFlags(Flags, EFieldRecordFlags::LastValueContinues);
			if (bContinuesValue)
			{
				if (Pending->PartialFieldIndex != FieldIndex)
				{
					Reader.Seek(Reader.Tell() + NumBytes);
					Pending->ForgetPartialValue();
					continue;
				}
				const int32 Start = Pending->PartialBytes.Num();
				Pending->PartialBytes.AddUninitialized(NumBytes);
				Reader.Serialize(Pending->PartialBytes.GetData() + Start, NumBytes);
				if (!bValueContinues)
				{
					StoreValue(FieldIndex, Pending->PartialSerial, MoveTemp(Pending->PartialBytes));
					Pending->ForgetPartialValue();
				}
				continue;
			}

			TArray<uint8> Bytes;
			Bytes.SetNumUninitialized(NumBytes);
			Reader.Serialize(Bytes.GetData(), NumBytes);
			if (bValueContinues)
			{
				Pending->PartialFieldIndex = FieldIndex;
				Pending->PartialSerial = Serial;
				Pending->PartialBytes = MoveTemp(Bytes);
				continue;
			}
			StoreValue(FieldIndex, Serial, MoveTemp(Bytes));
		}

		if (EnumHasAnyFlags(Flags, EFieldRecordFlags::OnReliableStream) && !RemovedObjectCells.Contains(ObjectCellID))
		{
			const TMap<uint32, FReliableRecord>* Stash = ReliableRecords.Find(ObjectCellID);
			if (Stash && Stash->Contains(Seq))
			{
				ClientMergeReliableRecord(ObjectCellID, Seq);
			}
			// The definitions stream delivers an object's reliable records in order: one at or below the newest received was merged already.
			else if (bKeep && Seq > LastReliableSeqs.FindRef(ObjectCellID))
			{
				PendingRecords.FindChecked(ObjectCellID).AwaitingReliableSeqs.AddUnique(Seq);
			}
		}
	}

	if (Reader.IsError())
	{
		UE_LOGF(LogVersePredicts, Error, "%ls: malformed <predicts> field packet", *DebugStr(NodeID()));
		return;
	}
	ClientRetryPendingFields();

	// Only a section without a record reports a payload's frame: a record's own frame goes with its fields once they apply.
	if (EmptyPayloadServerFrame != 0)
	{
		PredictsHooks::ClientOnPayloadReceived(this, EmptyPayloadServerFrame);
	}
}

bool AVersePredictsClientConnection::ClientMergeRecord(FVersePredictsID ObjectCellID, uint32 Seq, EFieldRecordFlags Flags, uint64 ServerFrame, uint8 PartIndex, uint32 SupersededSeq)
{
	if (Seq == 0)
	{
		PendingRecords.FindOrAdd(ObjectCellID);
		return true;
	}

	const FObjectSequence* Sequence = ObjectSequences.Find(ObjectCellID);
	FPendingRecords* Existing = PendingRecords.Find(ObjectCellID);
	if (EnumHasAnyFlags(Flags, EFieldRecordFlags::Resend))
	{
		// A resent record's values merge by serial; one newer than everything received is the newest record, sent again.
		UE::VersePredicts::FSeqRanges* Missing = MissingRecordSeqs.Find(ObjectCellID);
		bool bFillsGap = false;
		if (Missing && Missing->Remove(Seq))
		{
			if (Missing->IsEmpty())
			{
				MissingRecordSeqs.Remove(ObjectCellID);
			}
			// Delivery is in order, so no record older than this resend is still to come outside a resend.
			FPendingRecords& Pending = PendingRecords.FindOrAdd(ObjectCellID);
			Pending.FirstSeq = Pending.FirstSeq == 0 ? Seq : FMath::Min(Pending.FirstSeq, Seq);
			if (Seq > Pending.LastSeq)
			{
				Pending.LastSeq = Seq;
				Pending.ServerFrame = ServerFrame;
			}
			bFillsGap = true;
		}
		else if (Existing && Existing->FirstSeq > Seq && (!Sequence || Seq > Sequence->LastSeq))
		{
			ClientNoteSkippedRecords(ObjectCellID, Seq + 1, Existing->FirstSeq - 1);
			Existing->FirstSeq = Seq;
			bFillsGap = true;
		}
		if (bFillsGap)
		{
			ClientAccountRecordsUpTo(ObjectCellID, Seq, true);
			ClientAccountRecordsUpTo(ObjectCellID, SupersededSeq, false);
			return true;
		}
	}

	const bool bNextPart = Existing && Existing->bWaitingForParts && Seq == Existing->LastSeq;
	if ((Sequence && Seq <= Sequence->LastSeq) || (Existing && Existing->LastSeq != 0 && Seq <= Existing->LastSeq && !bNextPart))
	{
		return false;
	}

	if (UE::VersePredicts::FSeqRanges* Missing = MissingRecordSeqs.Find(ObjectCellID); Missing && Missing->Remove(Seq) && Missing->IsEmpty())
	{
		MissingRecordSeqs.Remove(ObjectCellID);
	}

	FPendingRecords& Pending = Existing ? *Existing : PendingRecords.Add(ObjectCellID);
	if (EnumHasAnyFlags(Flags, EFieldRecordFlags::Full) && !bNextPart)
	{
		ClientForgetMissingRecords(ObjectCellID);
		HighestKnownRecordSeqs.Add(ObjectCellID, Seq);
		Pending.LastFullSeq = Seq;
		ClientMergeReliableRecordsUpTo(ObjectCellID, Seq - 1);
	}
	else if (!bNextPart)
	{
		ClientAccountRecordsUpTo(ObjectCellID, Seq, true);
		ClientAccountRecordsUpTo(ObjectCellID, SupersededSeq, false);
	}
	if (Pending.LastSeq == 0)
	{
		Pending.FirstSeq = Seq;
	}

	const bool bPartLost = bNextPart ? PartIndex != Pending.NextPartIndex : PartIndex != 0;
	const bool bTailLost = !bNextPart && Pending.bWaitingForParts && !EnumHasAnyFlags(Flags, EFieldRecordFlags::Full);
	if (bPartLost || bTailLost)
	{
		uint32& AwaitingSince = ObjectsAwaitingFullRecord.FindOrAdd(ObjectCellID);
		AwaitingSince = FMath::Max(AwaitingSince, bPartLost ? Seq : Pending.LastSeq);
	}
	if (!bNextPart || bPartLost)
	{
		Pending.ForgetPartialValue();
	}
	Pending.NextPartIndex = static_cast<uint8>(PartIndex + 1);
	Pending.LastSeq = Seq;
	Pending.bWaitingForParts = EnumHasAnyFlags(Flags, EFieldRecordFlags::MorePartsFollow);
	Pending.ServerFrame = ServerFrame;
	return true;
}

bool AVersePredictsClientConnection::ClientIsObjectStateInFlight(FVersePredictsID ObjectCellID) const
{
	if (State == EState::Stale)
	{
		return false;
	}
	if (MissingRecordSeqs.Contains(ObjectCellID) || ObjectsAwaitingFullRecord.Contains(ObjectCellID))
	{
		return true;
	}
	const FPendingRecords* Pending = PendingRecords.Find(ObjectCellID);
	return Pending != nullptr && (Pending->bWaitingForParts || !Pending->AwaitingReliableSeqs.IsEmpty());
}

void AVersePredictsClientConnection::ClientMergeReliableRecord(FVersePredictsID ObjectCellID, uint32 Seq)
{
	TMap<uint32, FReliableRecord>* Records = ReliableRecords.Find(ObjectCellID);
	FReliableRecord* Record = Records ? Records->Find(Seq) : nullptr;
	if (!Record)
	{
		return;
	}

	FPendingRecords& Pending = PendingRecords.FindOrAdd(ObjectCellID);
	const TMap<uint32, uint32>* AppliedSerials = AppliedFieldSerials.Find(ObjectCellID);
	for (TPair<uint32, TArray<uint8>>& Field : Record->Fields)
	{
		const uint32* AppliedSerial = AppliedSerials ? AppliedSerials->Find(Field.Key) : nullptr;
		const FPendingField* Existing = Pending.Fields.Find(Field.Key);
		if ((AppliedSerial && *AppliedSerial > Record->Serial) || (Existing && Existing->Serial > Record->Serial))
		{
			continue;
		}
		FPendingField& Value = Pending.Fields.FindOrAdd(Field.Key);
		Value.ServerFrame = Record->ServerFrame;
		Value.Serial = Record->Serial;
		Value.Bytes = MoveTemp(Field.Value);
	}
	Pending.AwaitingReliableSeqs.Remove(Seq);
	Records->Remove(Seq);
	if (Records->IsEmpty())
	{
		ReliableRecords.Remove(ObjectCellID);
	}
}

void AVersePredictsClientConnection::ClientMergeReliableRecordsUpTo(FVersePredictsID ObjectCellID, uint32 Seq)
{
	if (const TMap<uint32, FReliableRecord>* Records = ReliableRecords.Find(ObjectCellID))
	{
		TArray<uint32, TInlineAllocator<4>> Seqs;
		for (const TPair<uint32, FReliableRecord>& Record : *Records)
		{
			if (Record.Key <= Seq)
			{
				Seqs.Add(Record.Key);
			}
		}
		Seqs.Sort();
		for (const uint32 RecordSeq : Seqs)
		{
			ClientMergeReliableRecord(ObjectCellID, RecordSeq);
		}
	}
	if (FPendingRecords* Pending = PendingRecords.Find(ObjectCellID))
	{
		Pending->AwaitingReliableSeqs.RemoveAll([Seq](uint32 Awaited) { return Awaited <= Seq; });
	}
}

bool AVersePredictsClientConnection::ClientApplyPendingRecords(FRepContext& RepContext, FVersePredictsID ObjectCellID, FPendingRecords& Pending)
{
	// An object's records wait for the definitions payload that carries its state with its header.
	FObjectSequence* Sequence = ObjectSequences.Find(ObjectCellID);
	if (!Sequence || Pending.bWaitingForParts || !Pending.AwaitingReliableSeqs.IsEmpty())
	{
		return false;
	}
	if (ClientObjectRelevancy && !ClientObjectRelevancy->IsRelevant(ObjectCellID))
	{
		return false;
	}
	if (!RepContext.FindObjectWithID(ObjectCellID))
	{
		return false;
	}

	// Applied now, an incomplete state would land on a predicted object's present frame; what completes it is a round trip away.
	const bool bWhole = !MissingRecordSeqs.Contains(ObjectCellID) && !ObjectsAwaitingFullRecord.Contains(ObjectCellID);
	if (!bWhole)
	{
		const double NowSeconds = FPlatformTime::Seconds();
		if (Pending.HeldSinceSeconds == 0.0)
		{
			Pending.HeldSinceSeconds = NowSeconds;
		}
		if (NowSeconds - Pending.HeldSinceSeconds < UE::VersePredicts::Private::MaxHeldRecordSeconds)
		{
			if (!bHeldRecordsRetryScheduled)
			{
				bHeldRecordsRetryScheduled = true;
				PredictsHooks::CallAfterDelay(static_cast<float>(UE::VersePredicts::Private::MaxHeldRecordSeconds), NodeID(), [WeakThis = MakeWeakObjectPtr(this)]()
				{
					if (AVersePredictsClientConnection* This = WeakThis.Get())
					{
						This->bHeldRecordsRetryScheduled = false;
						This->ClientRetryPendingFields();
					}
				});
			}
			return false;
		}
	}

	// Values outside the record sequence alone don't make a state of the server's.
	uint64 ServerFrame = 0;
	if (Pending.LastSeq != 0)
	{
		// A resend can fill a gap after newer records applied unframed: the state is then whole at the newest one.
		if (Pending.LastSeq > Sequence->LastSeq)
		{
			Sequence->LastSeq = Pending.LastSeq;
			Sequence->ServerFrame = Pending.ServerFrame;
		}
		ServerFrame = bWhole ? Sequence->ServerFrame : 0;
		if (!bWhole)
		{
			UnframedFields.FindOrAdd(ObjectCellID);
		}
	}
	if (ServerFrame != 0)
	{
		if (TMap<uint32, FPendingField>* Unframed = UnframedFields.Find(ObjectCellID))
		{
			for (TPair<uint32, FPendingField>& Field : *Unframed)
			{
				if (!Pending.Fields.Contains(Field.Key))
				{
					Pending.Fields.Add(Field.Key, MoveTemp(Field.Value));
				}
			}
			UnframedFields.Remove(ObjectCellID);
		}
	}
	else if (TMap<uint32, FPendingField>* Unframed = UnframedFields.Find(ObjectCellID))
	{
		for (const TPair<uint32, FPendingField>& Field : Pending.Fields)
		{
			const FPendingField* Kept = Unframed->Find(Field.Key);
			if (!Kept || Kept->Serial < Field.Value.Serial)
			{
				Unframed->Add(Field.Key, Field.Value);
			}
		}
	}
	for (TPair<uint32, FPendingField>& Field : Pending.Fields)
	{
		Field.Value.ServerFrame = ServerFrame;
	}

	ClientApplyFields(RepContext, ObjectCellID, Pending.Fields);
	if (!Pending.Fields.IsEmpty())
	{
		TMap<uint32, FPendingField>& Unresolved = PendingFields.FindOrAdd(ObjectCellID);
		for (TPair<uint32, FPendingField>& Field : Pending.Fields)
		{
			const FPendingField* Waiting = Unresolved.Find(Field.Key);
			if (!Waiting || Waiting->Serial < Field.Value.Serial)
			{
				Unresolved.Add(Field.Key, MoveTemp(Field.Value));
			}
		}
	}
	return true;
}

void AVersePredictsClientConnection::ClientDropSupersededObjectState(FRepContext& RepContext)
{
	for (const TPair<FVersePredictsID, uint32>& ObjectBase : CurrentPayloadObjectBases)
	{
		const FObjectSequence* Sequence = ObjectSequences.Find(ObjectBase.Key);
		TMap<FAnsiString, VersePredictsNet::FValueRef>* PayloadFields = RepContext.ClientPendingUpdate->Fields.Find(ObjectBase.Key);
		const TMap<uint32, uint32>* AppliedSerials = AppliedFieldSerials.Find(ObjectBase.Key);
		const FPredictsCell* HeaderCell = RepContext.Cells->Find(HeaderCellIDFrom(ObjectBase.Key));
		const VersePredictsNet::FReceivedFieldLayout* Layout = HeaderCell ? ReceivedFieldLayouts.Find(HeaderCell->ObjectHeader.ClassCellID) : nullptr;
		if (!Sequence || Sequence->LastSeq <= ObjectBase.Value || !PayloadFields || !AppliedSerials || !Layout)
		{
			continue;
		}

		for (int32 Position = 0; Position < Layout->FieldNames.Num(); ++Position)
		{
			const uint32* AppliedSerial = AppliedSerials->Find(static_cast<uint32>(Position + 1));
			VersePredictsNet::FValueRef* Ref = Layout->FieldNames[Position].IsEmpty() ? nullptr : PayloadFields->Find(Layout->FieldNames[Position]);
			if (Ref && AppliedSerial && *AppliedSerial > CurrentPayloadFieldSerial)
			{
				Ref->Prop->DestroyValue(Ref->Data);
				FMemory::Free(Ref->Data);
				PayloadFields->Remove(Layout->FieldNames[Position]);
			}
		}
		if (PayloadFields->IsEmpty())
		{
			RepContext.ClientPendingUpdate->Fields.Remove(ObjectBase.Key);
		}
	}
}

void AVersePredictsClientConnection::ClientApplyObjectBases(FRepContext& RepContext)
{
	const uint32 FieldSerial = CurrentPayloadFieldSerial;
	for (const TPair<FVersePredictsID, uint32>& ObjectBase : CurrentPayloadObjectBases)
	{
		const FVersePredictsID ObjectCellID = ObjectBase.Key;
		const uint32 BaseSeq = ObjectBase.Value;
		FObjectSequence& Sequence = ObjectSequences.FindOrAdd(ObjectCellID);
		if (Sequence.LastSeq > BaseSeq)
		{
			continue;
		}
		Sequence.LastSeq = BaseSeq;
		Sequence.ServerFrame = CurrentPayloadServerFrame;
		uint32& HighestKnown = HighestKnownRecordSeqs.FindOrAdd(ObjectCellID);
		HighestKnown = FMath::Max(HighestKnown, BaseSeq);
		if (UE::VersePredicts::FSeqRanges* Missing = MissingRecordSeqs.Find(ObjectCellID))
		{
			Missing->RemoveUpTo(BaseSeq);
			if (Missing->IsEmpty())
			{
				MissingRecordSeqs.Remove(ObjectCellID);
			}
		}
		if (const uint32* AwaitingSince = ObjectsAwaitingFullRecord.Find(ObjectCellID); AwaitingSince && *AwaitingSince <= BaseSeq)
		{
			ObjectsAwaitingFullRecord.Remove(ObjectCellID);
		}
		UnframedFields.Remove(ObjectCellID);
		ClientMergeReliableRecordsUpTo(ObjectCellID, BaseSeq);

		// The payload carried every field, so a value sent before it is older than the one applied.
		const FPredictsCell* HeaderCell = RepContext.Cells->Find(HeaderCellIDFrom(ObjectCellID));
		if (const VersePredictsNet::FReceivedFieldLayout* Layout = HeaderCell ? ReceivedFieldLayouts.Find(HeaderCell->ObjectHeader.ClassCellID) : nullptr)
		{
			TMap<uint32, uint32>& AppliedSerials = AppliedFieldSerials.FindOrAdd(ObjectCellID);
			for (int32 Position = 0; Position < Layout->FieldNames.Num(); ++Position)
			{
				uint32& AppliedSerial = AppliedSerials.FindOrAdd(static_cast<uint32>(Position + 1));
				AppliedSerial = FMath::Max(AppliedSerial, FieldSerial);
			}
		}

		auto DropOlderValues = [FieldSerial](TMap<uint32, FPendingField>& Fields)
		{
			for (auto It = Fields.CreateIterator(); It; ++It)
			{
				if (It.Value().Serial < FieldSerial)
				{
					It.RemoveCurrent();
				}
			}
		};
		if (TMap<uint32, FPendingField>* Unresolved = PendingFields.Find(ObjectCellID))
		{
			DropOlderValues(*Unresolved);
		}
		if (TMap<uint32, FPendingField>* IrrelevantRef = IrrelevantRefFields.Find(ObjectCellID))
		{
			DropOlderValues(*IrrelevantRef);
		}
		FPendingRecords* Pending = PendingRecords.Find(ObjectCellID);
		if (!Pending)
		{
			continue;
		}
		DropOlderValues(Pending->Fields);
		if (Pending->LastSeq <= BaseSeq)
		{
			Pending->FirstSeq = 0;
			Pending->LastSeq = 0;
			Pending->LastFullSeq = 0;
			Pending->bWaitingForParts = false;
		}
		else if (Pending->FirstSeq <= BaseSeq)
		{
			Pending->FirstSeq = BaseSeq + 1;
		}
		else if (Pending->LastFullSeq == 0)
		{
			ClientNoteSkippedRecords(ObjectCellID, BaseSeq + 1, Pending->FirstSeq - 1);
		}
		if (Pending->LastSeq == 0 && Pending->Fields.IsEmpty())
		{
			PendingRecords.Remove(ObjectCellID);
		}
	}
	CurrentPayloadObjectBases.Reset();
}

void AVersePredictsClientConnection::ClientNoteSkippedRecords(FVersePredictsID ObjectCellID, uint32 FirstSkipped, uint32 LastSkipped)
{
	if (FirstSkipped != 0 && FirstSkipped <= LastSkipped)
	{
		MissingRecordSeqs.FindOrAdd(ObjectCellID).Add(FirstSkipped, LastSkipped);
	}
}

void AVersePredictsClientConnection::ClientForgetMissingRecords(FVersePredictsID ObjectCellID)
{
	MissingRecordSeqs.Remove(ObjectCellID);
	ObjectsAwaitingFullRecord.Remove(ObjectCellID);
	HighestKnownRecordSeqs.Remove(ObjectCellID);
}

void AVersePredictsClientConnection::ClientAccountRecordsUpTo(FVersePredictsID ObjectCellID, uint32 LastSeq, bool bLastReceived)
{
	uint32* HighestKnown = HighestKnownRecordSeqs.Find(ObjectCellID);
	const FObjectSequence* Sequence = ObjectSequences.Find(ObjectCellID);
	if (HighestKnown == nullptr && Sequence == nullptr)
	{
		// Before the object's first state the numbers below are the base's to account for.
		if (bLastReceived)
		{
			HighestKnownRecordSeqs.Add(ObjectCellID, LastSeq);
		}
		return;
	}

	const uint32 Known = HighestKnown ? *HighestKnown : Sequence->LastSeq;
	if (LastSeq <= Known)
	{
		return;
	}
	ClientNoteSkippedRecords(ObjectCellID, Known + 1, bLastReceived ? LastSeq - 1 : LastSeq);
	HighestKnownRecordSeqs.FindOrAdd(ObjectCellID) = LastSeq;
}

void AVersePredictsClientConnection::ClientRetryPendingFields()
{
	if ((PendingRecords.IsEmpty() && PendingFields.IsEmpty()) || !ShouldApplyServerData())
	{
		return;
	}

	FRepContext RepContext;
	RepContext.CallerNode = NodeID();
	RepContext.ClientNode = NodeID();
	PredictsHooks::PreReplication(RepContext);

	for (auto It = PendingRecords.CreateIterator(); It; ++It)
	{
		if (ClientApplyPendingRecords(RepContext, It.Key(), It.Value()))
		{
			It.RemoveCurrent();
		}
	}
	for (auto It = PendingFields.CreateIterator(); It; ++It)
	{
		ClientApplyFields(RepContext, It.Key(), It.Value());
		if (It.Value().IsEmpty())
		{
			It.RemoveCurrent();
		}
	}
}

void AVersePredictsClientConnection::ClientApplyFields(FRepContext& RepContext, FVersePredictsID ObjectCellID, TMap<uint32, FPendingField>& Fields)
{
	using namespace UE::VersePredicts::Private;

	// Kept, not dropped: the definitions stream that says the object is relevant again can arrive after its re-sent fields.
	if (ClientObjectRelevancy && !ClientObjectRelevancy->IsRelevant(ObjectCellID))
	{
		return;
	}

	UObject* Object = RepContext.FindObjectWithID(ObjectCellID);
	if (!Object)
	{
		return;
	}
	const FPredictsCell* HeaderCell = RepContext.Cells->Find(HeaderCellIDFrom(ObjectCellID));
	const VersePredictsNet::FReceivedFieldLayout* Layout = HeaderCell ? ReceivedFieldLayouts.Find(HeaderCell->ObjectHeader.ClassCellID) : nullptr;
	if (!Layout)
	{
		UE_LOGF(LogVersePredicts, Warning, "%ls: no server field layout for its class %ls; %d field(s) dropped",
			*DebugStr(ObjectCellID), *Object->GetClass()->GetName(), Fields.Num());
		Fields.Reset();
		return;
	}

	auto FreeStaged = [](VersePredictsNet::FValueRef& Ref)
	{
		Ref.Prop->DestroyValue(Ref.Data);
		FMemory::Free(Ref.Data);
		Ref.Data = nullptr;
	};

	// Listeners index what they receive by ServerFrame, so values sent in different frames are handed over apart, oldest first.
	TArray<uint64, TInlineAllocator<4>> Frames;
	for (const TPair<uint32, FPendingField>& Field : Fields)
	{
		Frames.AddUnique(Field.Value.ServerFrame);
	}
	Algo::Sort(Frames);

#if !UE_BUILD_SHIPPING
	bool bAppliedAnyFrame = false;
#endif
	for (const uint64 ServerFrame : Frames)
	{
		TMap<FAnsiString, VersePredictsNet::FValueRef> Staged;
		FRepContext FieldContext{RepContext};
		FieldContext.GetObjectField = [&RepContext, &Staged](FVersePredictsID CellID, const FAnsiString& VarKey, VersePredictsNet::FValueRef& OutRef)
		{
			VersePredictsNet::FValueRef DestRef;
			RepContext.GetObjectField(CellID, VarKey, DestRef);
			check(DestRef.IsValid());
			VersePredictsNet::FValueRef& StagedRef = Staged.FindOrAdd(VarKey);
			if (!StagedRef.IsValid())
			{
				StagedRef.Prop = DestRef.Prop;
				StagedRef.Data = DestRef.Prop->AllocateAndInitializeValue();
			}
			OutRef = StagedRef;
		};

		for (auto It = Fields.CreateIterator(); It; ++It)
		{
			if (It.Value().ServerFrame != ServerFrame)
			{
				continue;
			}

			const TMap<uint32, uint32>* ObjectAppliedSerials = AppliedFieldSerials.Find(ObjectCellID);
			if (const uint32* AppliedSerial = ObjectAppliedSerials ? ObjectAppliedSerials->Find(It.Key()) : nullptr; AppliedSerial && *AppliedSerial > It.Value().Serial)
			{
				It.RemoveCurrent();
				continue;
			}

			const FAnsiString* VarKey = Layout->FindName(It.Key());
			if (!VarKey)
			{
				PREDICTS_LOG(Verbose, NodeID(), "%ls: field index %u has no matching var on this client's %ls; dropped",
					*DebugStr(ObjectCellID), It.Key(), *Object->GetClass()->GetName());
				It.RemoveCurrent();
				continue;
			}

			FMemoryReader Reader{It.Value().Bytes};
			FieldContext.Ar = &Reader;
			FieldContext.bClientUnresolvedRef = false;
			FieldContext.bClientIrrelevantRef = false;
			PredictsLoadFieldValue(ObjectCellID, *VarKey, FieldContext);
			if (FieldContext.bClientUnresolvedRef || Reader.IsError())
			{
				if (VersePredictsNet::FValueRef* StagedRef = Staged.Find(*VarKey))
				{
					FreeStaged(*StagedRef);
					Staged.Remove(*VarKey);
				}
				if (Reader.IsError())
				{
					UE_LOGF(LogVersePredicts, Error, "%ls.%s: malformed <predicts> field value; dropped", *DebugStr(ObjectCellID), **VarKey);
					It.RemoveCurrent();
				}
				continue;
			}

			AppliedFieldSerials.FindOrAdd(ObjectCellID).Add(It.Key(), It.Value().Serial);
			if (FieldContext.bClientIrrelevantRef)
			{
				IrrelevantRefFields.FindOrAdd(ObjectCellID).Add(It.Key(), MoveTemp(It.Value()));
			}
			It.RemoveCurrent();
		}

		if (!Staged.IsEmpty())
		{
			[[maybe_unused]] const bool bAppliedAny = ApplyPendingFields(RepContext, ObjectCellID, Staged, ServerFrame);
#if !UE_BUILD_SHIPPING
			bAppliedAnyFrame |= bAppliedAny;
#endif
		}
	}

#if !UE_BUILD_SHIPPING
	if (bAppliedAnyFrame && VersePredictsTest::ClientOnPayloadApplied.IsBound())
	{
		uint32 NewestAppliedSerial = 0;
		const TMap<uint32, uint32>* ObjectAppliedSerials = AppliedFieldSerials.Find(ObjectCellID);
		if (ObjectAppliedSerials)
		{
			for (const TPair<uint32, uint32>& Applied : *ObjectAppliedSerials)
			{
				NewestAppliedSerial = FMath::Max(NewestAppliedSerial, Applied.Value);
			}
		}

		// Fields of one record apply one by one here, so the object holds its state as of a serial only once no older value still waits for a reference.
		// A waiting value that a newer one of its field replaced is dropped on the next retry without applying, so it doesn't count.
		auto HasWaitingAtOrBelow = [NewestAppliedSerial, ObjectAppliedSerials](const TMap<uint32, FPendingField>& Waiting)
		{
			for (const TPair<uint32, FPendingField>& Field : Waiting)
			{
				const uint32* FieldAppliedSerial = ObjectAppliedSerials ? ObjectAppliedSerials->Find(Field.Key) : nullptr;
				const bool bSuperseded = FieldAppliedSerial && *FieldAppliedSerial > Field.Value.Serial;
				if (Field.Value.Serial <= NewestAppliedSerial && !bSuperseded)
				{
					return true;
				}
			}
			return false;
		};
		const TMap<uint32, FPendingField>* Unresolved = PendingFields.Find(ObjectCellID);
		if (NewestAppliedSerial != 0 && !HasWaitingAtOrBelow(Fields) && !(Unresolved && HasWaitingAtOrBelow(*Unresolved)))
		{
			const FVersePredictsID AppliedObjects[] = {ObjectCellID};
			const int32 PayloadIndex = static_cast<int32>(FMath::Min<uint32>(NewestAppliedSerial, MAX_int32));
			VersePredictsTest::ClientOnPayloadApplied.Broadcast(VersePredictsTest::FPayloadApplied{AppliedObjects, PayloadIndex, GetWorld(), NodeID()});
		}
	}
#endif
}

bool UE::VersePredicts::ServerHasFieldData(UNetConnection& Connection)
{
	FVersePredictsReplication* Replication = PredictsHooks::GetServerReplication();
	return Replication && Replication->ServerHasFieldData(Connection.GetConnectionHandle().GetParentConnectionId());
}

int32 UE::VersePredicts::ServerWriteFieldPacket(UNetConnection& Connection, int32 MaxBytes, TArray<uint8>& OutBytes)
{
	FVersePredictsReplication* Replication = PredictsHooks::GetServerReplication();
	return Replication ? Replication->ServerWriteFieldPacket(Connection.GetConnectionHandle().GetParentConnectionId(), MaxBytes, OutBytes) : 0;
}

void UE::VersePredicts::ServerOnFieldPacketDelivery(UNetConnection& Connection, int32 SectionCount, bool bLost)
{
	if (FVersePredictsReplication* Replication = PredictsHooks::GetServerReplication())
	{
		Replication->ServerOnFieldPacketDelivery(Connection.GetConnectionHandle().GetParentConnectionId(), SectionCount, bLost);
	}
}

#endif // WITH_ENGINE
