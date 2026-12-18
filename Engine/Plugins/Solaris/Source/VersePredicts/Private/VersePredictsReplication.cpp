// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePredictsReplication.h"

#if WITH_ENGINE
#include "Engine/ChildConnection.h"
#include "Engine/NetConnection.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Net/UnrealNetwork.h"
#include "Net/Core/PushModel/PushModel.h"
#include "TimerManager.h"
#include "VersePredictsContext.h"
#include "VersePredictsNetAnalytics.h"
#include "WorldTickDriver.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"
#include "Net/Iris/ReplicationSystem/ReplicationSystemUtil.h"
#endif

#include "Algo/AnyOf.h"
#include "Algo/StableSort.h"
#include "Compression/lz4.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "VerseNativeCVars.h"
#include "VersePredictsFieldCompression.h"
#include "VersePredictsLogging.h"
#include "VersePredictsModuleHooks.h"
#include "VersePredictsSerialization.h"
#include "VersePredictsTestHooks.h"
#include "VersePredictsTransport.h"

#if !WITH_ENGINE
#include "VersePredictsTesting.h"
#endif

static TArray<uint8> LZ4Compress(const TArray<uint8>& InData);
static bool LZ4Decompress(const TArray<uint8>& CompressedData, int32 UncompressedSize, TArray<uint8>& OutData);

static float GPredictsReplicationDelaySeconds = 0;
static FAutoConsoleVariableRef CVarPredictsReplicationDelaySeconds(
	TEXT("Verse.Predicts.ReplicationDelaySeconds"),
	GPredictsReplicationDelaySeconds,
	TEXT("Seconds from the first dirty mark to the replication pass that sends it. 0 runs the pass at the end of the same frame."));

using FRepContext = VersePredictsNet::FReplicationContext;

#if WITH_ENGINE
/** Longest a re-armed client keeps Cadence off waiting for its resync. */
static constexpr float MaxRearmResyncWaitSeconds = 30.0f;


void UE::VersePredicts::CloseConnection(UNetConnection& Connection, EPredictsConnectionCloseReason Reason)
{
	const UNetDriver* Driver = Connection.GetDriver();
	if (Driver && Driver->IsServer() && Connection.GetConnectionState() != USOCK_Closed)
	{
		PredictsHooks::ServerOnConnectionClosed(Connection, Reason);
	}
	Connection.Close();
}

void UE::VersePredicts::ClientReceiveDefinitions(UNetConnection& Connection, TConstArrayView64<uint8> Payload)
{
	FMemoryReaderView Reader{MakeMemoryView(Payload)};
	VersePredictsNet::FDefinitionsPayloadHeader Header;
	Reader << Header;
	if (Reader.IsError())
	{
		UE_LOGF(LogVersePredicts, Error, "Malformed <predicts> definitions payload on %ls; closing the connection", *Connection.Describe());
		CloseConnection(Connection, EPredictsConnectionCloseReason::MalformedDefinitions);
		return;
	}

	if (Header.bShared)
	{
		// A player's own first state holds the definitions shared before it; field records older than it are dropped against it.
		const bool bDefinitions = Header.Kind == VersePredictsNet::EDefinitionsPayloadKind::Definitions;
		bool bCountStats = true;
		PredictsHooks::ClientForEachStreamConnection(Connection, [Payload, bDefinitions, &bCountStats](AVersePredictsClientConnection& Client)
		{
			if (Client.bJoinedSharedState || !bDefinitions)
			{
				Client.ClientReceiveDefinitions(Payload, bCountStats);
				bCountStats = false;
			}
		});
		return;
	}
	if (AVersePredictsClientConnection* Client = PredictsHooks::ClientFindStreamConnection(Connection, Header.NodeID))
	{
		// Built on the client's state from before a re-arm, which the resync replaced.
		if (Header.SyncEpoch != Client->GetAppliedServerCutOffCount())
		{
			UE_LOGF(LogVersePredicts, Verbose, "<predicts> definitions for node %d from before its re-arm (epoch %u, now %u); dropped", Header.NodeID, Header.SyncEpoch, Client->GetAppliedServerCutOffCount());
			return;
		}
		Client->ClientReceiveDefinitions(Payload, /*bCountStats*/ true);
		Client->bJoinedSharedState |= Header.bJoinsShared != 0;
		return;
	}
	// A node is registered before it asks for its initial sync, so this is a splitscreen player that has since left; the connection's other players keep theirs.
	UE_LOGF(LogVersePredicts, Warning, "<predicts> definitions for unregistered node %d on %ls; dropped", Header.NodeID, *Connection.Describe());
}

void UE::VersePredicts::ClientReceiveFields(UNetConnection& Connection, TConstArrayView<uint8> Packet, FClientFieldPacketBuffers& Buffers)
{
	check(IsInGameThread());
	int64 WireBytes = Packet.Num();
	const bool bDecoded = VersePredictsNet::DecodeFieldPacket(Packet, Buffers.DecodedRecords,
		[&Connection, &WireBytes, &Buffers](
			int32 NodeID, TConstArrayView<uint8> Section, TOptional<VersePredictsNet::FEmptyFieldSection> EmptySection)
	{
		if (!EmptySection.IsSet())
		{
			++Buffers.NumSectionsWithRecordsReceived;
		}
		else if (Buffers.NumSectionsWithRecordsReceived < EmptySection->NumSectionsWithRecordsBefore)
		{
			// The server wrote this section before it heard that a section with records ahead of it was lost.
			// Its server frame is past records the server has yet to send again, so nothing is taken from it.
			return;
		}

		// A section carries the state of every player on the connection; NodeID is the lead the server wrote it for.
		const uint64 EmptyPayloadServerFrame = EmptySection.IsSet() ? EmptySection->ServerFrame : 0;
		bool bCountStats = true;
		PredictsHooks::ClientForEachStreamConnection(Connection,
			[Section, EmptyPayloadServerFrame, &bCountStats, &WireBytes](AVersePredictsClientConnection& Target)
		{
			FMemoryReaderView SectionReader{MakeMemoryView(Section)};
			Target.ClientReceiveFields(SectionReader, bCountStats, /*bFromDefinitions*/ false, WireBytes, EmptyPayloadServerFrame);
			bCountStats = false;
		});
		WireBytes = 0;
	});

	if (!bDecoded)
	{
		UE_LOGF(LogVersePredicts, Error, "Malformed <predicts> field packet on %ls", *Connection.Describe());
	}
}

uint64 VersePredictsNet::GetServerFrameStamp(const UWorld* World)
{
	if (World == nullptr)
	{
		return 0;
	}
	const IWorldTickDriver* Driver = World->GetWorldTickDriver();
	if (Driver == nullptr || !Driver->WantsToDriveWorld(World))
	{
		return 0;
	}
	const TOptional<UE::WorldTickDriver::FSimFrameType> SimulationFrame = Driver->GetSimulationFrame(World);
	/** The state at the end of this frame is applied by the client at the start of the next, so it is stamped frame + 1. */
	return SimulationFrame.IsSet() ? SimulationFrame.GetValue() + 1 : 0;
}
#endif

#if !WITH_ENGINE
namespace TestEnv = Verse::Predicts::Testing;
#endif

FVersePredictsReplication::FClientInfo* FVersePredictsReplication::FindClientForPlayer(APlayerController* Player)
{
	for (auto& [_, Client] : AllClients)
	{
		// TODO: comparing pointers might be insufficient; instead we might need to compare
		//		 PC->PlayerState->GetUniqueId() values.
		if (Client.Player == Player)
		{
			return &Client;
		}
	}

	return nullptr;
}

void FVersePredictsReplication::OnPlayerJoined(APlayerController* Player)
{
	if (!Player)
	{
		return;
	}

	if (FindClientForPlayer(Player))
	{
		return;
	}

	FClientInfo Info;
	Info.Player = Player;
	Info.State = FClientInfo::EState::WaitForConnection;

	AVersePredictsClientConnection* Conn;

#if WITH_ENGINE
	FActorSpawnParameters Params;
	Params.Owner = Player;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	UWorld* World = Player->GetWorld();
	check(World);
	Conn = World->SpawnActor<AVersePredictsClientConnection>(
		AVersePredictsClientConnection::StaticClass(),
		FVector::ZeroVector,
		FRotator::ZeroRotator,
		Params);
	Conn->Server_SetNodeID(FVersePredictsNode{AllocClientID()});
#else
	Conn = NewObject<AVersePredictsClientConnection>();
	const FVersePredictsNode Node = FVersePredictsNode{Player->PlayerId};
	check(Node.IsClient());
	check(FreeClientIDs.Contains(Node));
	FreeClientIDs.Remove(Node);
	Conn->Server_SetNodeID(Node);

	PredictsHooks::CallAfterDelay(0.1f, FVersePredictsNode::Server(), [MaybeConn = MakeWeakObjectPtr(Conn)]
	{
		if (AVersePredictsClientConnection* Conn = MaybeConn.Get())
		{
			// unit test env: simulate these two having replicated over
			TGuardValue DebugNetModeGuard{TestEnv::NodeID, Conn->NodeID()};
			Conn->OnRep_Owner();
			Conn->OnRep_NodeID();
		}
	});
#endif

	Info.Connection = Conn;

#if WITH_ENGINE
	// Opened now so the create handshake round trip overlaps the connection actor's replication and the initial sync request.
	IVersePredictsStreamTransport* Transport = UE::VersePredicts::GetStreamTransport();
	UNetConnection* NetConn = Player->GetNetConnection();
	UChildConnection* ChildConn = NetConn ? NetConn->GetUChildConnection() : nullptr;
	UNetConnection* ParentConn = ChildConn ? ChildConn->GetParentConnection() : NetConn;

	const bool bSplitScreen = ServerIsSplitScreenConnection(NetConn);
	if (bSplitScreen)
	{
		VersePredictsNet::FNodeSet SiblingNodes;
		for (const TPair<FVersePredictsNode, FClientInfo>& Other : AllClients)
		{
			const APlayerController* OtherPlayer = Other.Value.Player.Get();
			UNetConnection* OtherConn = OtherPlayer ? OtherPlayer->GetNetConnection() : nullptr;
			UChildConnection* OtherChild = OtherConn ? OtherConn->GetUChildConnection() : nullptr;
			if (OtherConn && (OtherChild ? OtherChild->GetParentConnection() : OtherConn) == ParentConn)
			{
				SiblingNodes.Add(Other.Key);
			}
		}
		SiblingNodes.ForEach([this](FVersePredictsNode Node) { ServerCutOffClient(Node, EClientCircuitBreakerTripReason::SplitScreen); });
	}

	// Players on one connection share its transport: the client hands each copy of the shared state to every one of them.
	bool bWantsStreams = Verse::GPredictsTransportUseDataStreams;
	for (const TPair<FVersePredictsNode, FClientInfo>& Other : AllClients)
	{
		const APlayerController* OtherPlayer = Other.Value.Player.Get();
		UNetConnection* OtherConn = OtherPlayer ? OtherPlayer->GetNetConnection() : nullptr;
		UChildConnection* OtherChild = OtherConn ? OtherConn->GetUChildConnection() : nullptr;
		if (OtherConn && ParentConn && (OtherChild ? OtherChild->GetParentConnection() : OtherConn) == ParentConn)
		{
			bWantsStreams = Other.Value.bUsesStreams;
			break;
		}
	}

	const uint32 ParentConnectionId = NetConn ? NetConn->GetConnectionHandle().GetParentConnectionId() : 0;
	const FOverloadedConnection* Overloaded = NetConn ? OverloadedConnections.Find(ParentConnectionId) : nullptr;
	const FStreamConnection* ExistingStreams = NetConn ? StreamConnections.Find(ParentConnectionId) : nullptr;
	// Also a connection whose breaker just tripped and whose players' cut-offs are still pending.
	const bool bJoinsOverloadedConnection = (Overloaded && Overloaded->NetConnection.Get() == ParentConn && !ExistingStreams)
		|| (ExistingStreams && ExistingStreams->NetConnection.Get() == ParentConn && ExistingStreams->NetBreaker.IsTripped());
	if (bSplitScreen)
	{
		Info.State = FClientInfo::EState::CutOff;
		Info.CutOffReason = EClientCircuitBreakerTripReason::SplitScreen;
		Conn->Server_CutOff(Info.CutOffReason);
		UE_LOGF(LogVersePredicts, Log, "%ls: <predicts> off for split screen: it joins a connection that carries splitscreen players", *DebugStr(Conn->NodeID()));
	}
	else if (bJoinsOverloadedConnection && bWantsStreams)
	{
		// The connection's <predicts> is off until a reset re-arms it, and the player is re-armed with it.
		Info.bUsesStreams = true;
		Info.ParentConnectionId = ParentConnectionId;
		Info.State = FClientInfo::EState::CutOff;
		Info.CutOffReason = Overloaded ? Overloaded->Reason : EClientCircuitBreakerTripReason::ConnectionOverload;
		Conn->Server_CutOff(Info.CutOffReason);
		PREDICTS_LOG(Log, FVersePredictsNode::Server(), "%ls joins a connection whose <predicts> is cut off for overload", *DebugStr(Conn->NodeID()));
	}
	else if (NetConn && bWantsStreams && Transport && ParentConn && Transport->AreStreamsClosing(*ParentConn))
	{
		// The connection's last player was just cut off or left: the streams open again once this player's client asks for its sync.
		Info.bUsesStreams = true;
		Info.ParentConnectionId = ParentConnectionId;
		Info.bReopenStreamsOnReady = true;
	}
	else if (NetConn && bWantsStreams && Transport)
	{
		Info.bUsesStreams = Transport->ServerOpenStreams(*NetConn);
		if (Info.bUsesStreams)
		{
			Info.ParentConnectionId = ParentConnectionId;
			FStreamConnection& StreamConnection = StreamConnections.FindOrAdd(Info.ParentConnectionId);
			if (StreamConnection.NetConnection.Get() != ParentConn)
			{
				StreamConnection = FStreamConnection{};
				StreamConnection.NetConnection = ParentConn;
				StreamConnection.DefinitionsMaxEnqueuedBytes = FMath::Max(Verse::GPredictsDefinitionsMaxEnqueuedBytes, 0);
			}
			StreamConnection.Nodes.AddUnique(Conn->NodeID());
		}
		PREDICTS_LOG(Log, FVersePredictsNode::Server(), "%ls replicates over %ls",
			*DebugStr(Conn->NodeID()), Info.bUsesStreams ? TEXT("data streams") : TEXT("the reliable RPC (data streams unavailable)"));
	}
	else if (NetConn && bWantsStreams)
	{
		PREDICTS_LOG(Warning, FVersePredictsNode::Server(), "%ls replicates over the reliable RPC: Verse.Predicts.Transport.UseDataStreams is set but the VersePredictsIris module isn't loaded",
			*DebugStr(Conn->NodeID()));
	}
#endif

	AllClients.Add(Info.Connection->NodeID(), Info);

	/** A client that left stays in AllClients until the next replication pass prunes it. */
	int32 NumValidClients = 0;
	for (const auto& [_, Client] : AllClients)
	{
		NumValidClients += Client.IsValid() ? 1 : 0;
	}
	Stats.PeakClients = FMath::Max(Stats.PeakClients, NumValidClients);
#if WITH_ENGINE
	TryRegisterNetAnalytics(Player->GetWorld());
#endif
}

#if WITH_ENGINE
void FVersePredictsReplication::TryRegisterNetAnalytics(UWorld* World)
{
	const UNetDriver* NetDriver = World ? World->GetNetDriver() : nullptr;
	if (NetDriver == nullptr || !NetDriver->AnalyticsAggregator.IsValid() || GameNetDriverAnalytics.HasSameObject(NetDriver->AnalyticsAggregator.Get()))
	{
		return;
	}

	if (NetDriver->AnalyticsAggregator->IsAnalyticsDataEnabled("VersePredicts.ServerStats") && REGISTER_NET_ANALYTICS(NetDriver->AnalyticsAggregator, FVersePredictsServerAnalyticsData, "VersePredicts.ServerStats").IsValid())
	{
		GameNetDriverAnalytics = NetDriver->AnalyticsAggregator;
	}
}
#endif

void FVersePredictsReplication::OnClientConnectionReady(AVersePredictsClientConnection* Connection)
{
	FClientInfo* Client = AllClients.Find(Connection->NodeID());
	if (!Client)
	{
		PREDICTS_LOG(Verbose, FVersePredictsNode::Server(),
			"OnClientConnectionReady: unknown connection %p; ignoring", Connection);
		return;
	}

	if (Client->State == FClientInfo::EState::CutOff)
	{
		return;
	}

	check(Client->State == FClientInfo::EState::WaitForConnection);
	Client->State = FClientInfo::EState::WaitForInitialSync;
	bAllClientsHadInitialSync = false;

#if WITH_ENGINE
	if (UNetConnection* NetConn = Connection->GetNetConnection(); NetConn && Client->bReopenStreamsOnReady)
	{
		Client->bReopenStreamsOnReady = false;
		UChildConnection* ChildConn = NetConn->GetUChildConnection();
		UNetConnection* ParentConn = ChildConn ? ChildConn->GetParentConnection() : NetConn;
		IVersePredictsStreamTransport* Transport = UE::VersePredicts::GetStreamTransport();
		if (Transport && Transport->ServerOpenStreams(*NetConn))
		{
			FStreamConnection& StreamConnection = StreamConnections.FindOrAdd(Client->ParentConnectionId);
			if (StreamConnection.NetConnection.Get() != ParentConn)
			{
				StreamConnection = FStreamConnection{};
				StreamConnection.NetConnection = ParentConn;
				StreamConnection.DefinitionsMaxEnqueuedBytes = FMath::Max(Verse::GPredictsDefinitionsMaxEnqueuedBytes, 0);
			}
			StreamConnection.Nodes.AddUnique(Connection->NodeID());
		}
		else
		{
			Client->bUsesStreams = false;
			PREDICTS_LOG(Warning, FVersePredictsNode::Server(), "%ls resyncs over the reliable RPC: its <predicts> data streams couldn't reopen", *DebugStr(Connection->NodeID()));
		}
	}

	if (UNetConnection* NetConn = Connection->GetNetConnection())
	{
		const uint32 ParentConnectionId = NetConn->GetConnectionHandle().GetParentConnectionId();
		// Iris reuses connection IDs: a node whose client is gone belongs to an earlier connection on this ID.
		FConnectionNodes& Nodes = NodesByConnectionID.FindOrAdd(ParentConnectionId);
		Nodes.RemoveAll([this](FVersePredictsNode Node)
		{
			const FClientInfo* Other = AllClients.Find(Node);
			if (!Other || !Other->IsValid())
			{
				ConnectionIdByNode[Node.Value] = 0;
				return true;
			}
			return false;
		});
		Nodes.AddUnique(Connection->NodeID());
		ConnectionIdByNode[Connection->NodeID().Value] = ParentConnectionId;
	}
#endif
}

bool FVersePredictsReplication::IsKnownClientConnection(FVersePredictsNode NodeID)
{
	return nullptr != AllClients.Find(NodeID);
}

bool FVersePredictsReplication::HasClients()
{
	return !AllClients.IsEmpty();
}

bool FVersePredictsReplication::IsClientConnection(FVersePredictsNode ClientNode, const AVersePredictsClientConnection* Connection) const
{
	const FClientInfo* Client = AllClients.Find(ClientNode);
	return Client && Connection && Client->Connection.Get() == Connection;
}

#if WITH_ENGINE
void FVersePredictsReplication::ServerForEachStreamConnection(TFunctionRef<void(UNetConnection& ParentConnection, const FConnectionNodes& Nodes)> Func) const
{
	for (const TPair<uint32, FStreamConnection>& Pair : StreamConnections)
	{
		UNetConnection* NetConnection = Pair.Value.NetConnection.Get();
		if (NetConnection && NetConnection->GetConnectionState() != USOCK_Closed)
		{
			Func(*NetConnection, Pair.Value.Nodes);
		}
	}
}
#endif

UNetConnection* FVersePredictsReplication::GetClientConnection(FVersePredictsNode ClientNode)
{
	FClientInfo* Client = AllClients.Find(ClientNode);
	check(Client);
	return Client->Connection->GetNetConnection();
}

APlayerController* FVersePredictsReplication::GetClientPlayer(FVersePredictsNode ClientNode)
{
	FClientInfo* Client = AllClients.Find(ClientNode);
	check(Client);
	return Client->Player.Get();
}

void FVersePredictsReplication::MarkDirty()
{
	if (AllClients.IsEmpty())
	{
		return;
	}

	bMarkedDirty = true;
	ScheduleReplicationPass();
}

void FVersePredictsReplication::ScheduleReplicationPass()
{
	if (bReplicating)
	{
		return;
	}
	bReplicating = true;

	PredictsHooks::CallAfterDelay(FMath::Max(0.0f, GPredictsReplicationDelaySeconds), FVersePredictsNode::Server(), [this]
	{
		ServerReplicateToClients();
	});
}

static bool CompressIntoChunk(TArray<uint8>&& Uncompressed, VersePredictsNet::FChunk& OutChunk)
{
	if (Uncompressed.IsEmpty())
	{
		return false;
	}

	if (Uncompressed.Num() <= VersePredictsNet::Config::PacketCompressionThresholdBytes)
	{
		FMemoryWriter Writer{Uncompressed, /* bPersistent = */ false, /* bAppend = */ true};
		int32 Zero{0}; // 0 means "not compressed"
		Writer << Zero;
		OutChunk.Data = ::MoveTemp(Uncompressed);
		return false;
	}

	int32 UncompressedSize = Uncompressed.Num();
	TArray<uint8> Compressed = LZ4Compress(Uncompressed);
	FMemoryWriter Writer{Compressed, /* bPersistent = */ false, /* bAppend = */ true};
	Writer << UncompressedSize; // append uncompressed size for decompressor
	OutChunk.Data = ::MoveTemp(Compressed);
	return true;
}

void FVersePredictsReplication::ServerMakeOutgoingPayload(FOutgoingPayload& Payload, FRepContext& RepContext)
{
	RepContext.ClientNode = Payload.Node;

	// main payload
	{
		TArray<uint8> Uncompressed;
		FMemoryWriter Writer{Uncompressed};

		uint64 ServerFrame{0};
#if WITH_ENGINE
		if (const FClientInfo* Client = AllClients.Find(Payload.Node))
		{
			if (const APlayerController* Player = Client->Player.Get())
			{
				ServerFrame = VersePredictsNet::GetServerFrameStamp(Player->GetWorld());
			}
		}
#endif
		Writer << ServerFrame;

#if WITH_ENGINE
		UE::Net::FNetBitArray ObjectsWithHeader;
		if (FClientInfo* StreamClient = FindStreamClient(Payload.Node); StreamClient && FindFieldLane(*StreamClient))
		{
			ServerWriteObjectsWithHeader(*StreamClient, RepContext, ObjectsWithHeader, Writer);
			RepContext.ServerObjectsWithHeader = &ObjectsWithHeader;
		}
#endif

		RepContext.Ar = &Writer;
		RepContext.bServerSerializedAnything = false;
		PredictsSerializeTopLevelSave(RepContext);
#if WITH_ENGINE
		RepContext.ServerObjectsWithHeader = nullptr;
#endif

		if (RepContext.bServerSerializedAnything)
		{
			Uncompressed.SetNum(Writer.Tell(), EAllowShrinking::No);
			int32 UncompressedSize = Uncompressed.Num();
			PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "outgoing payload size: %d bytes",
				UncompressedSize);
			const bool bCompressed = CompressIntoChunk(::MoveTemp(Uncompressed), Payload.Chunk);
			if (bCompressed)
			{
				PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "\t compressed size: %d bytes (%d%% smaller)",
					Payload.Chunk.Data.Num(), int32(100 * (1.0 - Payload.Chunk.Data.Num() / float(UncompressedSize))));
			}
		}
	}

	// OOB payload: relevancy changes and dead Object cells.
	// DeadBit encodes relevancy: set = irrelevant/dead, clear = relevant.
	check(RepContext.NetRelevancyState);
	bool bWroteOOB = false;
	{
		TArray<uint8> Uncompressed;
		FMemoryWriter Writer{Uncompressed};

		TSet<FVersePredictsID>& ClientChanges = RepContext.NetRelevancyState->ChangesByClient[RepContext.ClientNode.Value];
		for (FVersePredictsID CellID : ClientChanges)
		{
			const uint32 Slot = CellID.Seq();
			const bool bRelevant = RepContext.NetRelevancyState->IsRelevant(RepContext.ClientNode.Value, Slot);
			FVersePredictsID WireID = bRelevant ? CellID : CellID.AsDead();
			Writer << WireID.Value;
		}
		ClientChanges.Reset();

		for (FVersePredictsID CellID : *RepContext.DeadCells)
		{
			if (CellID.Kind() != EPredictsKind::Object)
			{
				continue;
			}
			FVersePredictsID DeadID = CellID.AsDead();
			Writer << DeadID.Value;
		}

		if (!Uncompressed.IsEmpty())
		{
			PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "outgoing OOB size: %d bytes",
				Uncompressed.Num());
			CompressIntoChunk(::MoveTemp(Uncompressed), Payload.OOBChunk);
			bWroteOOB = true;
		}
	}

	if (RepContext.bServerSerializedAnything || bWroteOOB)
	{
		++Stats.NumPayloads;
	}

	if (Payload.IsEmpty())
	{
		PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "no data to send to %ls; skipping",
			*DebugStr(Payload.Node));
		return;
	}

#if !UE_BUILD_SHIPPING
	// Only a payload with a main chunk counts, because that is what the client counts. Over the RPC, field writes travel only in the main chunk,
	// so an OOB-only payload carries nothing a test could wait on. A data-stream client's writes travel on the field lane, reported per pass instead.
	if (FClientInfo* Client = AllClients.Find(Payload.Node); Client && !Client->bUsesStreams && Client->Connection.IsValid() && !Payload.Chunk.Data.IsEmpty())
	{
		const int32 PayloadIndex = ++Client->Connection->PayloadsBuiltCount;
		if (VersePredictsTest::ServerOnPayloadBuilt.IsBound())
		{
			VersePredictsTest::ServerOnPayloadBuilt.Broadcast(Client->Player.Get(), PayloadIndex);
		}
	}
#endif
}

void FVersePredictsReplication::ServerRemoveStaleClients()
{
	PREDICTS_LOG_SCOPE(Verbose, FVersePredictsNode::Server(), "%s", __FUNCTION__);

	VersePredictsNet::FNodeSet DeadNodes;
	bool bAnyDead = false;
	for (const auto& [Node, Client] : AllClients)
	{
		if (!Client.IsValid())
		{
			PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(), "apparently disconnected: %ls", *DebugStr(Node));
			DeadNodes.Add(Node);
			bAnyDead = true;
		}
	}
	if (!bAnyDead)
	{
		return;
	}

	ServerDetachClients(DeadNodes);
	DeadNodes.ForEach([this](FVersePredictsNode Node) { AllClients.Remove(Node); });
	PredictsHooks::RemoveStaleClients(DeadNodes);
	FreeClientIDs.Add(DeadNodes);
}

void FVersePredictsReplication::ServerDetachClients(const VersePredictsNet::FNodeSet& Nodes)
{
	OutgoingPayloads.RemoveAll([&Nodes](const FOutgoingPayload& Payload) { return Nodes.Contains(Payload.Node); });
	// Scope changes on the connection would otherwise keep queuing relevancy changes for the nodes.
	Nodes.ForEach([this](FVersePredictsNode Node)
	{
		ConnectionIdByNode[Node.Value] = 0;
	});
	for (auto MapIt = NodesByConnectionID.CreateIterator(); MapIt; ++MapIt)
	{
		Nodes.ForEach([&MapIt](FVersePredictsNode Node) { MapIt->Value.Remove(Node); });
		if (MapIt->Value.IsEmpty())
		{
			MapIt.RemoveCurrent();
		}
	}
#if WITH_ENGINE
	Nodes.ForEach([this](FVersePredictsNode Node) { ServerForgetStreamNode(Node); });
#endif
	PredictsHooks::ServerUnlinkClients(Nodes);
}

void FVersePredictsReplication::ServerCutOffClient(FVersePredictsNode ClientNode, EClientCircuitBreakerTripReason Reason)
{
	FClientInfo* Client = AllClients.Find(ClientNode);
	if (!Client || Client->State == FClientInfo::EState::CutOff)
	{
		return;
	}
	if (!Verse::GPredictsCircuitBreakerCutOffServerData && Reason != EClientCircuitBreakerTripReason::SplitScreen)
	{
		Client->bCutOffPending = false;
		return;
	}

	if (Reason == EClientCircuitBreakerTripReason::SplitScreen)
	{
		UE_LOGF(LogVersePredicts, Log, "%ls: <predicts> off for split screen: its connection now carries splitscreen players; the server sends this client no more <predicts> data", *DebugStr(ClientNode));
	}
	// The client already saw its own trip; an overload cut-off is the server's call alone.
	else if (IsServerTripReason(Reason))
	{
		UE_LOGF(LogVersePredicts, Warning, "%ls: <predicts> circuit breaker tripped (%ls); the server sends this client no more <predicts> data", *DebugStr(ClientNode), LexToString(Reason));
	}
	else
	{
		UE_LOGF(LogVersePredicts, Log, "%ls: <predicts> circuit breaker tripped (%ls); the server sends this client no more <predicts> data", *DebugStr(ClientNode), LexToString(Reason));
	}
	Client->State = FClientInfo::EState::CutOff;
	Client->CutOffReason = Reason;
	// A reset that arrived while this cut-off was pending still applies after it.
	Client->bCutOffPending = false;
	Client->bReopenStreamsOnReady = false;
	if (Reason != EClientCircuitBreakerTripReason::SplitScreen)
	{
		++Stats.NumClientsCutOff;
	}

	VersePredictsNet::FNodeSet CutNodes;
	CutNodes.Add(ClientNode);
	ServerDetachClients(CutNodes);

#if WITH_ENGINE
	if (AVersePredictsClientConnection* Connection = Client->Connection.Get())
	{
		Connection->Server_CutOff(Reason);
	}
#endif
}

bool FVersePredictsReplication::IsClientCutOff(FVersePredictsNode ClientNode) const
{
	const FClientInfo* Client = AllClients.Find(ClientNode);
	return Client && Client->State == FClientInfo::EState::CutOff;
}

void FVersePredictsReplication::ServerRequestRearm(FVersePredictsNode ClientNode)
{
#if WITH_ENGINE
	FClientInfo* Client = AllClients.Find(ClientNode);
	if (!Client)
	{
		return;
	}
	// A trip the server didn't act on, or one it is about to: the reset that follows it in the same order of RPCs is the client's own.
	if (Client->State != FClientInfo::EState::CutOff && !Client->bCutOffPending)
	{
		if (AVersePredictsClientConnection* Connection = Client->Connection.Get())
		{
			Connection->Client_ResetCircuitBreaker();
		}
		return;
	}

	Client->bRearmRequested = true;
	Client->bRearmWaitLogged = false;
	ServerTryRearm(ClientNode, *Client);
#endif
}

#if WITH_ENGINE
bool FVersePredictsReplication::ServerIsSplitScreenConnection(UNetConnection* NetConn)
{
	if (Verse::GPredictsEnableWithSplitScreen || !NetConn)
	{
		return false;
	}
	UChildConnection* ChildConn = NetConn->GetUChildConnection();
	UNetConnection* ParentConn = ChildConn ? ChildConn->GetParentConnection() : NetConn;
	if (!ParentConn)
	{
		return false;
	}
	if (ParentConn->Children.IsEmpty())
	{
		return SplitScreenConnections.Contains(ParentConn);
	}

	bool bAlreadyKnown = false;
	SplitScreenConnections.Add(ParentConn, &bAlreadyKnown);
	if (!bAlreadyKnown)
	{
		for (auto It = SplitScreenConnections.CreateIterator(); It; ++It)
		{
			if (!It->IsValid())
			{
				It.RemoveCurrent();
			}
		}
	}
	return true;
}

bool FVersePredictsReplication::ServerTryRearm(FVersePredictsNode ClientNode, FClientInfo& Client)
{
	AVersePredictsClientConnection* Connection = Client.Connection.Get();
	UNetConnection* NetConn = Connection ? Connection->GetNetConnection() : nullptr;
	const UNetDriver* Driver = NetConn ? NetConn->GetDriver() : nullptr;
	if (!Client.bRearmRequested || Client.State != FClientInfo::EState::CutOff || !Driver)
	{
		return false;
	}
	if (ServerIsSplitScreenConnection(NetConn))
	{
		Client.bRearmRequested = false;
		UE_LOGF(LogVersePredicts, Log, "%ls: <predicts> stays off until reconnect: its connection carries splitscreen players", *DebugStr(ClientNode));
		return false;
	}

	auto Wait = [&Client, ClientNode](const TCHAR* Why)
	{
		if (!Client.bRearmWaitLogged)
		{
			Client.bRearmWaitLogged = true;
			UE_LOGF(LogVersePredicts, Log, "%ls: <predicts> stays off after its circuit breaker reset until %ls", *DebugStr(ClientNode), Why);
		}
		return false;
	};

	const double NowSeconds = Driver->GetElapsedTime();
	if (Client.LastRearmSeconds >= 0.0 && NowSeconds - Client.LastRearmSeconds < Verse::GPredictsCircuitBreakerMinRearmIntervalSeconds)
	{
		return Wait(TEXT("Verse.Predicts.CircuitBreaker.MinRearmIntervalSeconds have passed since its last re-arm"));
	}

	FStreamConnection* StreamConnection = Client.bUsesStreams ? StreamConnections.Find(Client.ParentConnectionId) : nullptr;
	if (Client.bUsesStreams && !StreamConnection)
	{
		UChildConnection* ChildConn = NetConn->GetUChildConnection();
		UNetConnection* ParentConn = ChildConn ? ChildConn->GetParentConnection() : NetConn;
		// Whichever player's trip closed the streams, the connection's overload decides whether they reopen.
		const FOverloadedConnection* Overloaded = OverloadedConnections.Find(Client.ParentConnectionId);
		if (Overloaded && Overloaded->NetConnection.Get() == ParentConn)
		{
			if (Overloaded->NumTrips >= 2 || Overloaded->NumInitialSyncOverflows >= 2)
			{
				Client.bRearmRequested = false;
				UE_LOGF(LogVersePredicts, Log, "%ls: <predicts> stays off until reconnect: %s twice", *DebugStr(ClientNode), Overloaded->NumTrips >= 2 ? "its connection tripped for overload" : "the definitions stream couldn't take its initial sync");
				return false;
			}
			if (!Overloaded->Health.IsHealthy(UE::VersePredicts::Private::FNetBreakerParams::FromConsoleVariables()))
			{
				return Wait(TEXT("its connection has looked healthy for Verse.Predicts.NetBreaker.RearmHealthySeconds"));
			}
		}
		IVersePredictsStreamTransport* Transport = UE::VersePredicts::GetStreamTransport();
		if (!Transport || !ParentConn || Transport->AreStreamsClosing(*ParentConn))
		{
			return Wait(TEXT("its connection's old <predicts> streams have closed"));
		}
		Client.bReopenStreamsOnReady = true;
	}
	else if (StreamConnection)
	{
		if (StreamConnection->NetBreaker.IsTripped())
		{
			return Wait(TEXT("its connection's pending overload cut-off has applied"));
		}
		StreamConnection->Nodes.AddUnique(ClientNode);
	}

	UE_LOGF(LogVersePredicts, Log, "%ls: <predicts> circuit breaker reset; the server resyncs this client", *DebugStr(ClientNode));
	Client.bRearmRequested = false;
	Client.LastRearmSeconds = NowSeconds;
	Client.State = FClientInfo::EState::WaitForConnection;
	Client.bSentOwnStreamState = false;
	Client.bJoinedSharedStreamState = false;
	Connection->Server_Rearm();
	return true;
}
#endif

void FVersePredictsReplication::ServerReplicateToClients()
{
#if !WITH_ENGINE
	// TODO: add multiplayer support to the frankentest env
	check(TestEnv::GetTestMode() == TestEnv::ETestMode::ServerAndClient || AllClients.Num() <= 1);
#endif

	PREDICTS_LOG_SCOPE(Verbose, FVersePredictsNode::Server(), "%s", __FUNCTION__);

	check(bReplicating);
	bReplicating = false;

	ServerRemoveStaleClients();
#if WITH_ENGINE
	ServerApplyPendingCutOffs();
#endif

	if (AllClients.IsEmpty())
	{
		return;
	}

#if !WITH_ENGINE
	if (TestEnv::IsFrankenClient())
	{
		AVersePredictsClientConnection* ClientConnection{nullptr};
		ForEachReadyClient([&](FVersePredictsNode Node) {
			ClientConnection = AllClients.FindChecked(Node).Connection.Get();
		});
		check(ClientConnection);

		while (TestEnv::ClientReadReplicationSignal())
		{
			TArray<uint8> Packet;
			TestEnv::ClientRead(Packet);
			ClientConnection->Client_ReceiveDataFromServer(Packet);
		}
		return;
	}
#endif

#if WITH_ENGINE
	// Nothing was marked since the last pass that built payloads, so there is none to build: a client due a payload gets an empty one.
	if (!bMarkedDirty)
	{
		if (Verse::GPredictsSendEmptyPayloads)
		{
			for (TPair<FVersePredictsNode, FClientInfo>& Entry : AllClients)
			{
				ServerSendEmptyPayload(Entry.Key, Entry.Value);
			}
			ScheduleReplicationPass();
		}
		return;
	}
#endif // WITH_ENGINE

	if (OutgoingPayloads.IsEmpty())
	{
		bMarkedDirty = false;
		bAllClientsHadInitialSync = true;
#if WITH_ENGINE
		ServerAssignStreamLeads();
#endif
		for (auto& [Node, Client] : AllClients)
		{
			if (Client.bCutOffPending)
			{
				continue;
			}
			switch (Client.State)
			{
			case FClientInfo::EState::CutOff:
			case FClientInfo::EState::WaitForConnection:
				// skip
				break;
			case FClientInfo::EState::WaitForInitialSync:
				Client.State = FClientInfo::EState::HadInitialSync;
				[[fallthrough]];
			case FClientInfo::EState::HadInitialSync:
#if WITH_ENGINE
				if (IsStreamFollower(Node, Client))
				{
					break;
				}
#endif
				OutgoingPayloads.Add(FOutgoingPayload{.Node = Node, .bAddressed = Client.bUsesStreams && !Client.bJoinedSharedStreamState});
				break;
			}
		}
		// A player's own payload already holds what its connection's shared payload of the same pass carries, so it must arrive after it.
		Algo::StableSortBy(OutgoingPayloads, &FOutgoingPayload::bAddressed);

		if (!OutgoingPayloads.IsEmpty())
		{
			FRepContext RepContext;
			RepContext.Ar = nullptr;
			RepContext.CallerNode = FVersePredictsNode::Server();
			PredictsHooks::PreReplication(RepContext);
#if WITH_ENGINE
			ServerForgetDeadFieldLaneCells(*RepContext.DeadCells);
			TSet<TPair<FVersePredictsID, uint32>> FieldsToEncode;
#if !UE_BUILD_SHIPPING
			if (VersePredictsTest::ServerOnPayloadBuilt.IsBound())
			{
				// A value this pass or a later one captures gets a serial at or above the lane's next one; a resend keeps its original serial.
				for (const TPair<uint32, FStreamConnection>& Entry : StreamConnections)
				{
					const int32 PassSerial = static_cast<int32>(FMath::Min<uint32>(Entry.Value.Lane.NextSerial, MAX_int32));
					for (const FVersePredictsNode Node : Entry.Value.Nodes)
					{
						const FClientInfo* Client = AllClients.Find(Node);
						if (Client && Client->bUsesStreams && Client->IsValid())
						{
							VersePredictsTest::ServerOnPayloadBuilt.Broadcast(Client->Player.Get(), PassSerial);
						}
					}
				}
			}
#endif
#endif
			for (FOutgoingPayload& Payload : OutgoingPayloads)
			{
#if WITH_ENGINE
				FClientInfo& Client = AllClients.FindChecked(Payload.Node);
				RepContext.KindMask = Client.bUsesStreams ? static_cast<uint8>(~(1u << static_cast<uint32>(EPredictsKind::Object))) : 0xFF;
				ServerMakeOutgoingPayload(Payload, RepContext);
				const FStreamConnection* StreamConnection = FindStreamConnection(Client);
				if (StreamConnection && StreamConnection->Lead == Payload.Node)
				{
					ServerHarvestFieldLane(Client, RepContext, FieldsToEncode);
				}
#else
				ServerMakeOutgoingPayload(Payload, RepContext);
#endif
			}
#if WITH_ENGINE
			ServerMatchFollowersToLeads(RepContext);
			RepContext.KindMask = 0xFF;
			ServerEncodeFieldValues(RepContext, FieldsToEncode);
#endif
			PredictsHooks::PostReplication(RepContext);
		}
	}

	auto&& SendChunk = [&](FOutgoingPayload& Payload)
	{
		if (Payload.IsEmpty())
		{
			return false;
		}

		FClientInfo* Client = AllClients.Find(Payload.Node);
		check(Client && Client->IsValid());

		TArray<uint8> Packet;
		FMemoryWriter PacketWriter{Packet};
#if WITH_ENGINE
		uint32 SyncEpoch = Client->Connection->GetServerCutOffCount();
		PacketWriter << SyncEpoch;
#endif
		ServerWriteOneOutgoingPayloadChunk(PacketWriter, Payload);
		if (Packet.IsEmpty())
		{
			return false;
		}
		Stats.BytesSent += Packet.Num();

#if WITH_ENGINE
		Client->Connection->Client_ReceiveDataFromServer(Packet);
#else
		if (TestEnv::GetTestMode() == TestEnv::ETestMode::ServerOnly)
		{
			TestEnv::ClientWriteReplicationSignal(true);
			TestEnv::ClientWrite(Packet);
		}
		else
		{
			Client->Connection->Client_ReceiveDataFromServer(Packet);
		}
#endif
		return true;
	};

	bool bSentAnything{false};
	for (TArray<FOutgoingPayload>::TIterator PayloadIt{OutgoingPayloads.CreateIterator()}; PayloadIt; ++PayloadIt)
	{
#if WITH_ENGINE
		FClientInfo* Client = AllClients.Find(PayloadIt->Node);
		if (Client && Client->bUsesStreams)
		{
			bSentAnything |= ServerSendToStreams(*PayloadIt);
			FStreamConnection* StreamConnection = FindStreamConnection(*Client);
			if (StreamConnection && StreamConnection->Lead == PayloadIt->Node)
			{
				FFieldLane& Lane = StreamConnection->Lane;
				if (!Lane.bSkippingPass)
				{
					ServerSendOversizeFields(*Client, Lane);
					const UNetConnection* ParentConn = StreamConnection->NetConnection.Get();
					const UNetDriver* Driver = ParentConn ? ParentConn->GetDriver() : nullptr;
					const double NowSeconds = Driver ? Driver->GetElapsedTime() : 0.0;
					if (Verse::GPredictsFieldLaneCoalesceFrames)
					{
						ServerStampCoalescedFieldChanges(Lane, NowSeconds);
					}
					else
					{
						ServerQueueFieldFrames(Lane, NowSeconds);
					}
					if (Lane.HasDirtyFields())
					{
						// A record carries its server frame, so the pass needs no empty payload.
						Client->LastPayloadSeconds = NowSeconds;
					}
					else
					{
						ServerSendEmptyPayload(PayloadIt->Node, *Client);
					}
				}
				// Field values go out on the field stream, so a pass that only harvested them, or skipped them, still needs the next tick's pass.
				bSentAnything |= Lane.HasDirtyFields() || Lane.bSkippingPass;
			}
		}
		else if (PayloadIt->IsEmpty())
		{
			// The pass has nothing for this client: a payload it is due still goes, empty, and doesn't keep the pass going.
			if (Client)
			{
				ServerSendEmptyPayload(PayloadIt->Node, *Client);
			}
		}
		else if (SendChunk(*PayloadIt))
		{
			bSentAnything = true;
			// The client takes a payload's frame in once it has all of it, so the payload counts when its last chunk goes.
			if (Client && PayloadIt->IsEmpty())
			{
				Client->LastPayloadSeconds = GetNetSeconds(*Client);
			}
		}
#else // WITH_ENGINE
		bSentAnything |= SendChunk(*PayloadIt);
#endif // WITH_ENGINE
		// Kept in order: a player's first state must reach it after its connection's shared payload.
		if (PayloadIt->IsEmpty())
		{
			PayloadIt.RemoveCurrent();
		}
	}

	if (!bSentAnything)
	{
		OutgoingPayloads = {};

		if (bAllClientsHadInitialSync)
		{
#if !WITH_ENGINE
			if (TestEnv::GetTestMode() == TestEnv::ETestMode::ServerOnly)
			{
				TestEnv::ClientWriteReplicationSignal(false);
			}
#else // !WITH_ENGINE
			// The pass keeps its schedule with nothing left to send: the next one sends an empty payload to each client due one.
			if (Verse::GPredictsSendEmptyPayloads)
			{
				ScheduleReplicationPass();
			}
#endif // !WITH_ENGINE
			return;
		}
	}

	MarkDirty();
}

#if WITH_ENGINE
double FVersePredictsReplication::GetNetSeconds(const FClientInfo& Client)
{
	const APlayerController* Player = Client.Player.Get();
	const UNetConnection* NetConnection = Player ? Player->GetNetConnection() : nullptr;
	const UNetDriver* Driver = NetConnection ? NetConnection->GetDriver() : nullptr;
	return Driver ? Driver->GetElapsedTime() : 0.0;
}

bool FVersePredictsReplication::ServerSentPayloadWithin(const APlayerController& Player, double Seconds) const
{
	for (const TPair<FVersePredictsNode, FClientInfo>& Entry : AllClients)
	{
		if (Entry.Value.Player.Get() != &Player)
		{
			continue;
		}
		// The lane's sections reach every player of a stream connection, so its lead answers for them.
		const FClientInfo* Client = &Entry.Value;
		if (const FStreamConnection* StreamConnection = Client->bUsesStreams ? StreamConnections.Find(Client->ParentConnectionId) : nullptr)
		{
			Client = AllClients.Find(StreamConnection->Lead);
		}
		return Client != nullptr && Client->State == FClientInfo::EState::HadInitialSync && !Client->bCutOffPending
			&& Client->LastPayloadSeconds > 0.0 && GetNetSeconds(*Client) - Client->LastPayloadSeconds <= Seconds;
	}
	return false;
}

void FVersePredictsReplication::ServerSendEmptyPayload(FVersePredictsNode Node, FClientInfo& Client)
{
	const APlayerController* Player = Client.Player.Get();
	if (!Verse::GPredictsSendEmptyPayloads || Player == nullptr || !Client.Connection.IsValid() || Client.State != FClientInfo::EState::HadInitialSync || Client.bCutOffPending)
	{
		return;
	}

	// Without a world tick driver a payload carries no server frame, so an empty one would carry nothing at all.
	const uint64 ServerFrame = VersePredictsNet::GetServerFrameStamp(Player->GetWorld());
	const double NowSeconds = GetNetSeconds(Client);
	if (ServerFrame == 0 || NowSeconds - Client.LastPayloadSeconds < Verse::GPredictsEmptyPayloadAfterSeconds)
	{
		return;
	}

	if (Client.bUsesStreams)
	{
		// The lane's section reaches every player of the connection, so its lead stands for them.
		FStreamConnection* StreamConnection = FindStreamConnection(Client);
		if (StreamConnection == nullptr || StreamConnection->Lead != Node || StreamConnection->Lane.bSkippingPass || StreamConnection->Lane.HasDirtyFields())
		{
			return;
		}
		StreamConnection->Lane.ServerFrame = ServerFrame;
		StreamConnection->Lane.bEmptySectionDue = true;
		Client.LastPayloadSeconds = NowSeconds;
		return;
	}

	TArray<uint8> Frame;
	FMemoryWriter FrameWriter{Frame};
	uint64 PayloadFrame = ServerFrame;
	FrameWriter << PayloadFrame;
	FOutgoingPayload Payload{.Node = Node};
	CompressIntoChunk(::MoveTemp(Frame), Payload.Chunk);

	TArray<uint8> Packet;
	FMemoryWriter PacketWriter{Packet};
	uint32 SyncEpoch = Client.Connection->GetServerCutOffCount();
	PacketWriter << SyncEpoch;
	ServerWriteOneOutgoingPayloadChunk(PacketWriter, Payload);
	Stats.BytesSent += Packet.Num();
	Client.Connection->Client_ReceiveDataFromServer(Packet);
	Client.LastPayloadSeconds = NowSeconds;
}

bool FVersePredictsReplication::ServerSendToStreams(FOutgoingPayload& Payload)
{
	if (Payload.IsEmpty())
	{
		return false;
	}

	FClientInfo& Client = AllClients.FindChecked(Payload.Node);

	if (Payload.bAddressed && !Client.bJoinedSharedStreamState)
	{
		const FStreamConnection* StreamConnection = FindStreamConnection(Client);
		const FClientInfo* Lead = StreamConnection ? AllClients.Find(StreamConnection->Lead) : nullptr;
		const VersePredictsNet::FDirtyCells* DirtyCells = PredictsHooks::ServerDirtyCells();
		const VersePredictsNet::FNetRelevancyState* Relevancy = PredictsHooks::ServerNetRelevancy();
		Client.bJoinedSharedStreamState = StreamConnection && (StreamConnection->Lead == Payload.Node
			|| (Lead && Lead->bJoinedSharedStreamState && DirtyCells && Relevancy
				&& DirtyCells->IsSameAsNode(StreamConnection->Lead, Payload.Node) && Relevancy->HasSamePendingChanges(StreamConnection->Lead, Payload.Node)));
	}

	VersePredictsNet::FDefinitionsPayloadHeader Header;
	Header.bShared = Payload.bAddressed ? 0 : 1;
	Header.bJoinsShared = (Payload.bAddressed && Client.bJoinedSharedStreamState) ? 1 : 0;
	Header.NodeID = Payload.Node.Value;
	Header.OOBBytes = Payload.OOBChunk.Data.Num();
	// TODO: Untested with splitscreen. A shared payload carries no epoch: stream order and bJoinedSharedState keep it from a re-armed player until its resync.
	// Cover one player re-armed while its sibling keeps the streams.
	Header.SyncEpoch = (Payload.bAddressed && Client.Connection.IsValid()) ? Client.Connection->GetServerCutOffCount() : 0;

	TArray64<uint8> Framed;
	FMemoryWriter64 Writer{Framed};
	Writer << Header;
	Writer.Serialize(Payload.OOBChunk.Data.GetData(), Payload.OOBChunk.Data.Num());
	Writer.Serialize(Payload.Chunk.Data.GetData(), Payload.Chunk.Data.Num());
	Payload.Chunk = {};
	Payload.OOBChunk = {};

	Client.bSentOwnStreamState = true;
	ServerEnqueueDefinitionsOrClose(Client, Payload.Node, MoveTemp(Framed));
	return true;
}

void FVersePredictsReplication::ServerEnqueueDefinitionsOrClose(FClientInfo& Client, FVersePredictsNode Node, TArray64<uint8>&& Framed)
{
	UNetConnection* NetConn = Client.Connection.IsValid() ? Client.Connection->GetNetConnection() : nullptr;
	// The streams belong to the parent connection, shared by its splitscreen players: closing a child's would leave them broken.
	UChildConnection* ChildConn = NetConn ? NetConn->GetUChildConnection() : nullptr;
	UNetConnection* ParentConn = ChildConn ? ChildConn->GetParentConnection() : NetConn;
	const int64 FramedBytes = Framed.Num();
	IVersePredictsStreamTransport* Transport = UE::VersePredicts::GetStreamTransport();
	if (Client.bCutOffPending)
	{
		return;
	}

	FStreamConnection* StreamConnection = FindStreamConnection(Client);
	const bool bCanCutOff = StreamConnection && ParentConn && CanNetBreakerCutOff(ParentConn->GetWorld());
	// Checked here too, so one large payload can't take the backlog past the limit between two samples.
	const double HardBacklogFraction = UE::VersePredicts::Private::FNetBreakerParams::FromConsoleVariables().HardBacklogFraction;
	if (bCanCutOff && Transport && StreamConnection->NetBreaker.IsPastInitialSync() && HardBacklogFraction > 0.0 && StreamConnection->DefinitionsMaxEnqueuedBytes > 0)
	{
		IVersePredictsStreamTransport::FStreamsHealth Health;
		if (Transport->ServerGetStreamsHealth(*ParentConn, Health)
			&& static_cast<double>(Health.DefinitionsQueuedBytes + FramedBytes) >= HardBacklogFraction * static_cast<double>(StreamConnection->DefinitionsMaxEnqueuedBytes))
		{
			UE_LOGF(LogVersePredicts, Warning, "%ls: <predicts> definitions backlog would reach %lld of its %lld bytes; cutting <predicts> off for the connection", *DebugStr(Node), Health.DefinitionsQueuedBytes + FramedBytes, StreamConnection->DefinitionsMaxEnqueuedBytes);
			ServerQueueOverloadCutOff(Client.ParentConnectionId, *StreamConnection, EClientCircuitBreakerTripReason::ConnectionOverload);
			return;
		}
	}

	if (NetConn && Transport && Transport->ServerEnqueueDefinitions(*NetConn, MoveTemp(Framed)))
	{
		Stats.BytesSent += FramedBytes;
	}
	else if (bCanCutOff)
	{
		// The client stops applying the stream when it's cut off, so the definitions lost here don't matter.
		const bool bInitialSync = !StreamConnection->NetBreaker.IsPastInitialSync();
		UE_LOGF(LogVersePredicts, Warning, "%ls: <predicts> definitions stream can't take more data%s; cutting <predicts> off for the connection", *DebugStr(Node), bInitialSync ? " during an initial sync" : "");
		ServerQueueOverloadCutOff(Client.ParentConnectionId, *StreamConnection, bInitialSync ? EClientCircuitBreakerTripReason::InitialSyncOverflow : EClientCircuitBreakerTripReason::ConnectionOverload);
	}
	else
	{
		// A lost definition can't be recovered: the client would hold cells the server considers delivered.
		UE_LOGF(LogVersePredicts, Error, "%ls: <predicts> definitions stream can't take more data; closing the connection", *DebugStr(Node));
		if (ParentConn)
		{
			UE::VersePredicts::CloseConnection(*ParentConn, EPredictsConnectionCloseReason::DefinitionsBacklog);
		}
	}
}
#endif

static void WriteOneChunk(FArchive& NetAr, VersePredictsNet::FChunk& Chunk, int32 Budget)
{
	if (Chunk.Data.IsEmpty())
	{
		VersePredictsNet::FChunkHeader Header;
		Header.bIsLastChunk = true;
		Header.ChunkOffset = 0;
		Header.ChunkSize = 0;
		PredictsSerializeChunkHeader(Header, NetAr);
		return;
	}

	VersePredictsNet::FChunkHeader Header;
	Header.ChunkSize = FMath::Min(Budget, Chunk.Data.Num() - Chunk.Pos);
	Header.ChunkOffset = Chunk.Pos;

	const int32 NextPos = Chunk.Pos + Header.ChunkSize;
	Header.bIsLastChunk = NextPos == Chunk.Data.Num();

	PredictsSerializeChunkHeader(Header, NetAr);
	NetAr.Serialize(&Chunk.Data[Chunk.Pos], Header.ChunkSize);

	if (Header.bIsLastChunk)
	{
		Chunk = {};
	}
	else
	{
		Chunk.Pos = NextPos;
	}
}

void FVersePredictsReplication::ServerWriteOneOutgoingPayloadChunk(FArchive& NetAr, FOutgoingPayload& Payload)
{
	static constexpr int32 ChunkBudget =
		VersePredictsNet::Config::ReplicationChunkSizeBytes - sizeof(VersePredictsNet::FChunkHeader);
	static_assert(ChunkBudget > 0);

	PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "send to %ls (payload %d bytes remaining, oob %d bytes remaining)",
		*DebugStr(Payload.Node), Payload.Chunk.Data.Num() - Payload.Chunk.Pos, Payload.OOBChunk.Data.Num() - Payload.OOBChunk.Pos);

	WriteOneChunk(NetAr, Payload.Chunk, ChunkBudget);
	WriteOneChunk(NetAr, Payload.OOBChunk, ChunkBudget);
}

#if !WITH_ENGINE
void FVersePredictsReplication::AddReferencedObjects(FReferenceCollector& Collector)
{
	// when running in the engine client connections are transitively kept alive by their parent
	// APlayerController. when running tests we have to keep connections alive explicitly:
	for (auto& [Node, Client] : AllClients)
	{
		Collector.AddReferencedObject(Client.Connection);
		Collector.AddReferencedObject(Client.Player);
	}
}
#endif

AVersePredictsClientConnection::AVersePredictsClientConnection()
{
#if WITH_ENGINE
	// nb: these flags must be set here (not after construction) because engine systems use the
	//	   initial values of these fields to determine replication/relevancy policy, and don't
	//	   re-read them later
	bAlwaysRelevant = true;
	bReplicates = true;
	bOnlyRelevantToOwner = true;
#endif
}

void AVersePredictsClientConnection::Server_SetNodeID(FVersePredictsNode NodeID)
{
	check(NodeID.IsClient());
	RawNodeID = NodeID;
#if WITH_ENGINE
	MARK_PROPERTY_DIRTY_FROM_NAME(AVersePredictsClientConnection, RawNodeID, this);
#endif
}

#if WITH_ENGINE
void AVersePredictsClientConnection::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	FDoRepLifetimeParams Params;
	Params.bIsPushBased = true;
	DOREPLIFETIME_WITH_PARAMS_FAST(AVersePredictsClientConnection, RawNodeID, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(AVersePredictsClientConnection, ServerCutOffCount, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(AVersePredictsClientConnection, ServerCutOffReason, Params);
}
#endif

void AVersePredictsClientConnection::OnRep_Owner()
{
	Super::OnRep_Owner();
	TryRequestInitialSyncFromServer();
}

void AVersePredictsClientConnection::OnRep_NodeID()
{
	TryRequestInitialSyncFromServer();
}

void AVersePredictsClientConnection::TryRequestInitialSyncFromServer()
{
	if (State != EState::Connecting)
	{
		return;
	}
#if WITH_ENGINE
	if (!GetOwner())
	{
		return;
	}
#endif
	if (!NodeID().IsValid())
	{
		return;
	}

#if WITH_ENGINE
	UWorld* World = GetWorld();
	check(World);
	check(World->IsGameWorld());
#endif

	if (!NodeID().IsClient())
	{
		return;
	}

#if WITH_ENGINE
	// The server opens the streams again once this client asks for its sync: a create reaching a stream still closing here would fail the connection.
	IVersePredictsStreamTransport* Transport = UE::VersePredicts::GetStreamTransport();
	UNetConnection* NetConn = GetNetConnection();
	if (Transport && NetConn && Transport->AreStreamsClosing(*NetConn))
	{
		if (!bInitialSyncRetryScheduled)
		{
			bInitialSyncRetryScheduled = true;
			World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this]()
			{
				bInitialSyncRetryScheduled = false;
				TryRequestInitialSyncFromServer();
			}));
		}
		return;
	}
#endif

	PREDICTS_LOG(Verbose, NodeID(), "predicts-net-ready; telling server");
	State = EState::Connected;
	PredictsHooks::OnClientConnectionReady(NodeID(), this);
	Server_OnClientConnectionReady();
	// A player that joined a cut-off connection learns of it before it has a client state to trip.
	if (IsServerCutOff())
	{
		PredictsHooks::ClientOnServerCutOff(NodeID());
	}
}

/** Returns false, with OutData unspecified, when the payload is too short to hold its size or doesn't decompress. */
static bool DecompressPayload(VersePredictsNet::FChunk& Pending, TArray<uint8>& OutData)
{
	if (Pending.Data.IsEmpty())
	{
		OutData.Reset();
		return true;
	}

	const int32 DataSize{Pending.Data.Num() - 4};
	if (DataSize < 0)
	{
		UE_LOGF(LogVersePredicts, Warning, "Invalid <predicts> payload: %d byte(s) is too short to hold its size.", Pending.Data.Num());
		return false;
	}

	FMemoryReader Reader{Pending.Data};
	Reader.Seek(DataSize); // uncompressed size stored at the end

	int32 UncompressedSize{0};
	Reader << UncompressedSize;

	if (UncompressedSize == 0)
	{
		Pending.Data.SetNum(DataSize, EAllowShrinking::No);
		OutData = MoveTemp(Pending.Data);
		return true;
	}

	Pending.Data.SetNum(DataSize, EAllowShrinking::No);

	if (!LZ4Decompress(Pending.Data, UncompressedSize, OutData))
	{
		UE_LOGF(LogVersePredicts, Warning, "Invalid <predicts> payload: LZ4 decompression failed (compressed size %d, original size %d).",
			Pending.Data.Num(), UncompressedSize);
		return false;
	}
	return true;
}

void AVersePredictsClientConnection::Client_ReceiveDataFromServer_Implementation(const TArray<uint8>& Packet)
{
	if (State == EState::Stale)
	{
		PREDICTS_LOG(VeryVerbose, NodeID(), "ignore server packet (stale connection)");
		return;
	}

#if !WITH_ENGINE
	TGuardValue DebugNetModeGuard{TestEnv::NodeID, NodeID()};
#endif
	PREDICTS_LOG_SCOPE(VeryVerbose, NodeID(), "got packet from server (size = %d)", Packet.Num());

	if (ClientStats != nullptr)
	{
		ClientStats->BytesReceived += Packet.Num();
	}

	FMemoryReader PacketReader{Packet};
#if WITH_ENGINE
	// A reliable chunk sent before a re-arm can land after it: it continues a payload the resync replaced.
	uint32 SyncEpoch = 0;
	PacketReader << SyncEpoch;
	if (SyncEpoch != AppliedServerCutOffCount)
	{
		PREDICTS_LOG(Verbose, NodeID(), "ignore server packet from before the re-arm (epoch %u, now %u)", SyncEpoch, AppliedServerCutOffCount);
		return;
	}
#endif
	bool bHaveCompletePayload = false;
	bool bHaveCompleteOOB = false;
	if (!ReadOnePayloadChunk(PacketReader, PendingPayload, bHaveCompletePayload)
		|| !ReadOnePayloadChunk(PacketReader, PendingOOBPayload, bHaveCompleteOOB)
		|| !PacketReader.AtEnd())
	{
		ClientHandleDataStreamDesync();
		return;
	}

	if (bHaveCompleteOOB)
	{
		if (!ClientApplyOOBData(PendingOOBPayload))
		{
			ClientHandleDataStreamDesync();
			return;
		}
		PendingOOBPayload = {};
	}

	if (!bHaveCompletePayload)
	{
		return;
	}

	ClientQueuePayload(MoveTemp(PendingPayload.Data));
	PendingPayload = {};
}

bool AVersePredictsClientConnection::ClientApplyOOBData(VersePredictsNet::FChunk& CompressedOOB)
{
	PREDICTS_LOG(VeryVerbose, NodeID(), "apply OOB data");

	TArray<uint8> OOBData;
	if (!DecompressPayload(CompressedOOB, OOBData))
	{
		return false;
	}

	check(ClientObjectRelevancy);
	FMemoryReader OOBReader{OOBData};
	TArray<FVersePredictsID, TInlineAllocator<16>> ReenteringCells;
	while (!OOBReader.AtEnd())
	{
		FVersePredictsID CellID;
		OOBReader << CellID.Value;
		bool bRelevant = !CellID.IsDead();
		CellID = CellID.ClearDead();
		ClientObjectRelevancy->Set(CellID, bRelevant);
		if (bRelevant)
		{
			ReenteringCells.Add(CellID);
		}
#if WITH_ENGINE
		// Its field records wait for the state the server sends with its header when it is relevant again.
		if (!bRelevant)
		{
			ObjectSequences.Remove(CellID);
			ClientForgetMissingRecords(CellID);
			UnframedFields.Remove(CellID);
		}
#endif
	}

	if (!ReenteringCells.IsEmpty())
	{
		PredictsHooks::ClientOnObjectsReenteringScope(NodeID(), ReenteringCells);
	}

#if WITH_ENGINE
	if (!ReenteringCells.IsEmpty())
	{
		for (TPair<FVersePredictsID, TMap<uint32, FPendingField>>& Object : IrrelevantRefFields)
		{
			const TMap<uint32, uint32>* AppliedSerials = AppliedFieldSerials.Find(Object.Key);
			for (TPair<uint32, FPendingField>& Field : Object.Value)
			{
				const uint32* AppliedSerial = AppliedSerials ? AppliedSerials->Find(Field.Key) : nullptr;
				TMap<uint32, FPendingField>& Pending = PendingFields.FindOrAdd(Object.Key);
				const FPendingField* Waiting = Pending.Find(Field.Key);
				if (AppliedSerial && *AppliedSerial == Field.Value.Serial && (!Waiting || Waiting->Serial < Field.Value.Serial))
				{
					Pending.Add(Field.Key, MoveTemp(Field.Value));
				}
				if (Pending.IsEmpty())
				{
					PendingFields.Remove(Object.Key);
				}
			}
		}
		IrrelevantRefFields.Reset();
	}
#endif

	return true;
}

void AVersePredictsClientConnection::ClientQueuePayload(TArray<uint8>&& CompressedPayload)
{
	QueuedCompressedPayloads.Add(new TArray<uint8>{MoveTemp(CompressedPayload)});
	TryAdvancePayloadQueue();
}

#if WITH_ENGINE
void AVersePredictsClientConnection::ClientReceiveDefinitions(TConstArrayView64<uint8> Payload, bool bCountStats)
{
	if (State == EState::Stale)
	{
		PREDICTS_LOG(VeryVerbose, NodeID(), "ignore server definitions (stale connection)");
		return;
	}

	if (ClientStats != nullptr && bCountStats)
	{
		ClientStats->BytesReceived += Payload.Num();
	}

	FMemoryReaderView Reader{MakeMemoryView(Payload)};
	VersePredictsNet::FDefinitionsPayloadHeader Header;
	Reader << Header;
	bDefinitionsOverStreams = true;
	if (!Reader.IsError() && Header.Kind == VersePredictsNet::EDefinitionsPayloadKind::Fields)
	{
		ClientReceiveFields(Reader, bCountStats, /*bFromDefinitions*/ true);
		return;
	}
	if (!Reader.IsError() && Header.Kind == VersePredictsNet::EDefinitionsPayloadKind::CompressedFields)
	{
		TArray64<uint8> Records;
		if (!VersePredictsNet::DecompressFieldPayload(Payload.RightChop(Reader.Tell()), Records))
		{
			// Reliable state the client can't read leaves it behind for good, so the connection goes, as when the definitions stream fails.
			UE_LOGF(LogVersePredicts, Error, "%ls: malformed compressed <predicts> fields payload (%" INT64_FMT " bytes); closing the connection", *DebugStr(NodeID()), Payload.Num());
			if (UNetConnection* NetConnection = GetNetConnection())
			{
				UE::VersePredicts::CloseConnection(*NetConnection, EPredictsConnectionCloseReason::MalformedFields);
			}
			return;
		}
		FMemoryReaderView RecordsReader{MakeMemoryView(Records)};
		ClientReceiveFields(RecordsReader, bCountStats, /*bFromDefinitions*/ true);
		return;
	}
	// A section that isn't empty ends with its uncompressed size.
	const int64 MainBytes = Reader.TotalSize() - Reader.Tell() - Header.OOBBytes;
	if (Reader.IsError() || Header.OOBBytes > Reader.TotalSize() - Reader.Tell()
		|| (Header.OOBBytes > 0 && Header.OOBBytes < static_cast<int32>(sizeof(int32))) || (MainBytes > 0 && MainBytes < static_cast<int64>(sizeof(int32))))
	{
		UE_LOGF(LogVersePredicts, Error, "%ls: malformed <predicts> definitions payload (%" INT64_FMT " bytes)", *DebugStr(NodeID()), Payload.Num());
		return;
	}
	VersePredictsNet::FChunk OOB;
	OOB.Data.SetNumUninitialized(Header.OOBBytes);
	Reader.Serialize(OOB.Data.GetData(), Header.OOBBytes);
	TArray<uint8> Main;
	Main.SetNumUninitialized(static_cast<int32>(Reader.TotalSize() - Reader.Tell()));
	Reader.Serialize(Main.GetData(), Main.Num());
	if (Reader.IsError())
	{
		UE_LOGF(LogVersePredicts, Error, "%ls: malformed <predicts> definitions payload (%" INT64_FMT " bytes)", *DebugStr(NodeID()), Payload.Num());
		return;
	}

	PREDICTS_LOG_SCOPE(VeryVerbose, NodeID(), "got definitions from server (OOB %d bytes, main %d bytes)", OOB.Data.Num(), Main.Num());
	if (!OOB.Data.IsEmpty())
	{
		if (!ClientApplyOOBData(OOB))
		{
			ClientHandleDataStreamDesync();
			return;
		}
		ClientRetryPendingFields();
	}
	if (!Main.IsEmpty())
	{
		ClientQueuePayload(MoveTemp(Main));
	}
}
#endif

bool AVersePredictsClientConnection::ReadOnePayloadChunk(FArchive& NetAr, VersePredictsNet::FChunk& PendingChunk, bool& bOutIsComplete)
{
	VersePredictsNet::FChunkHeader Header;
	PredictsSerializeChunkHeader(Header, NetAr);

	const int64 BytesLeft = NetAr.TotalSize() - NetAr.Tell();
	if (NetAr.IsError() || Header.ChunkOffset != PendingChunk.Pos || Header.ChunkSize < 0 || Header.ChunkSize > BytesLeft)
	{
		UE_LOGF(LogVersePredicts, Warning, "Invalid <predicts> data chunk: offset %d (expected %d), size %d, %lld byte(s) left in the packet.",
			Header.ChunkOffset, PendingChunk.Pos, Header.ChunkSize, BytesLeft);
		return false;
	}

	if (Header.ChunkSize > 0)
	{
		PendingChunk.Data.AddUninitialized(Header.ChunkSize);
		NetAr.Serialize(&PendingChunk.Data[PendingChunk.Pos], Header.ChunkSize);
		PendingChunk.Pos += Header.ChunkSize;
	}

	bOutIsComplete = Header.bIsLastChunk != 0;
	return true;
}

/** The server can't be asked to resend lost stream data, and later payloads would build on state this client never received. */
void AVersePredictsClientConnection::ClientHandleDataStreamDesync()
{
	PREDICTS_LOG(Error, NodeID(), "the server's <predicts> data stream is out of step; no longer applying <predicts> data from the server");

	const FVersePredictsNode Node = NodeID();
	ClientStopApplyingServerData();
	PredictsHooks::ClientOnDataStreamDesync(Node);
}

void AVersePredictsClientConnection::ClientStopApplyingServerData()
{
	PendingPayload = {};
	PendingOOBPayload = {};
	CurrentPayload.Reset();
	CurrentPayloadServerFrame = 0;
	QueuedCompressedPayloads.Empty();
	// Their timers are the client state's, which a resync replaces: a later retry must be able to schedule again.
	bRetryScheduled = false;
#if WITH_ENGINE
	// A re-arm's resync starts from nothing, as a new connection's does.
	PendingRecords.Empty();
	ReliableRecords.Empty();
	LastReliableSeqs.Empty();
	ObjectSequences.Empty();
	MissingRecordSeqs.Empty();
	HighestKnownRecordSeqs.Empty();
	ObjectsAwaitingFullRecord.Empty();
	UnframedFields.Empty();
	PendingFields.Empty();
	CurrentPayloadFieldSerial = 0;
	CurrentPayloadObjectBases.Empty();
	AppliedFieldSerials.Empty();
	IrrelevantRefFields.Empty();
	RemovedObjectCells.Empty();
	NextRemovedObjectCellsPruneSeconds = 0.0;
	ReceivedFieldLayouts.Empty();
	bDefinitionsOverStreams = false;
	bJoinedSharedState = false;
	bHeldRecordsRetryScheduled = false;
#endif
	bAwaitingRearmResync = false;
	MarkStale();
}

void AVersePredictsClientConnection::ClientRestartAfterRearm()
{
	if (IsServerCutOff() || State == EState::Connecting)
	{
		return;
	}
	if (State != EState::Stale)
	{
		ClientStopApplyingServerData();
	}
	State = EState::Connecting;
	bAwaitingRearmResync = true;
#if WITH_ENGINE
	// A resync with nothing in it sends no payload to end the wait.
	if (UWorld* World = GetWorld())
	{
		FTimerHandle WaitHandle;
		World->GetTimerManager().SetTimer(WaitHandle, FTimerDelegate::CreateWeakLambda(this, [this, RearmCount = ServerCutOffCount]()
		{
			if (ServerCutOffCount == RearmCount)
			{
				ClientEndRearmResyncWait();
			}
		}), MaxRearmResyncWaitSeconds, false);
	}
#endif
	TryRequestInitialSyncFromServer();
}

#if WITH_ENGINE
void AVersePredictsClientConnection::ClientEndRearmResyncWait()
{
	if (bAwaitingRearmResync)
	{
		bAwaitingRearmResync = false;
		verse::FPredictsContextDelegates::OnClientCircuitBreakerChanged.Broadcast(GetWorld());
	}
}
#endif

void AVersePredictsClientConnection::Client_ResetCircuitBreaker_Implementation()
{
	PredictsHooks::ClientResetOwnCircuitBreaker(NodeID());
}

void AVersePredictsClientConnection::Server_OnCircuitBreakerTripped_Implementation(uint8 Reason)
{
#if WITH_ENGINE
	// Overload is the server's own verdict.
	if (Reason >= static_cast<uint8>(EClientCircuitBreakerTripReason::ConnectionOverload))
	{
		PREDICTS_LOG(Warning, NodeID(), "ignoring a client circuit breaker trip with reason %u", Reason);
		return;
	}
	if (FVersePredictsReplication* Rep = PredictsHooks::GetServerReplication(); Rep && Rep->IsClientConnection(NodeID(), this))
	{
		Rep->ServerCutOffClient(NodeID(), static_cast<EClientCircuitBreakerTripReason>(Reason));
	}
#endif
}

void AVersePredictsClientConnection::Server_RequestCircuitBreakerReset_Implementation()
{
#if WITH_ENGINE
	if (FVersePredictsReplication* Rep = PredictsHooks::GetServerReplication(); Rep && Rep->IsClientConnection(NodeID(), this))
	{
		Rep->ServerRequestRearm(NodeID());
	}
#endif
}

void AVersePredictsClientConnection::OnRep_ServerCutOff()
{
	if (ServerCutOffCount == AppliedServerCutOffCount)
	{
		return;
	}
	AppliedServerCutOffCount = ServerCutOffCount;
	if (IsServerCutOff())
	{
		PredictsHooks::ClientOnServerCutOff(NodeID());
	}
	else
	{
		PredictsHooks::ClientOnServerRearm(NodeID(), *this);
	}
}

EClientCircuitBreakerTripReason AVersePredictsClientConnection::GetServerCutOffReason() const
{
	return ServerCutOffReason <= static_cast<uint8>(EClientCircuitBreakerTripReason::SplitScreen)
		? static_cast<EClientCircuitBreakerTripReason>(ServerCutOffReason)
		: EClientCircuitBreakerTripReason::ConnectionOverload;
}

#if WITH_ENGINE
void AVersePredictsClientConnection::Server_CutOff(EClientCircuitBreakerTripReason Reason)
{
	if (!IsServerCutOff())
	{
		ServerCutOffReason = static_cast<uint8>(Reason);
		MARK_PROPERTY_DIRTY_FROM_NAME(AVersePredictsClientConnection, ServerCutOffReason, this);
		++ServerCutOffCount;
		MARK_PROPERTY_DIRTY_FROM_NAME(AVersePredictsClientConnection, ServerCutOffCount, this);
	}
}

void AVersePredictsClientConnection::Server_Rearm()
{
	if (IsServerCutOff())
	{
		++ServerCutOffCount;
		MARK_PROPERTY_DIRTY_FROM_NAME(AVersePredictsClientConnection, ServerCutOffCount, this);
	}
}
#endif

void AVersePredictsClientConnection::TryAdvancePayloadQueue()
{
	PREDICTS_LOG_SCOPE(Verbose, NodeID(), "%s", __FUNCTION__);

	if (!ShouldApplyServerData())
	{
		return;
	}

	for (;;)
	{
		if (!CurrentPayload.IsSet())
		{
			if (QueuedCompressedPayloads.IsEmpty())
			{
				return;
			}

			PREDICTS_LOG(Verbose, NodeID(), "advancing payload queue (%d remaining)",
				QueuedCompressedPayloads.Num());

			VersePredictsNet::FChunk Compressed;
			Compressed.Data = MoveTemp(QueuedCompressedPayloads[0]);
			QueuedCompressedPayloads.RemoveAt(0);

			VersePredictsNet::FChunk& Payload = CurrentPayload.Emplace();
			if (!DecompressPayload(Compressed, Payload.Data))
			{
				ClientHandleDataStreamDesync();
				return;
			}

			/** Each payload starts with the server frame it was serialized at; 0 when it carries nothing. */
			CurrentPayloadServerFrame = 0;
#if WITH_ENGINE
			CurrentPayloadFieldSerial = 0;
			CurrentPayloadObjectBases.Reset();
#endif
			if (!Payload.Data.IsEmpty())
			{
				FMemoryReader FrameReader{Payload.Data};
				FrameReader << CurrentPayloadServerFrame;
#if WITH_ENGINE
				if (bDefinitionsOverStreams)
				{
					uint32 NumObjectBases = 0;
					FrameReader << CurrentPayloadFieldSerial;
					FrameReader << NumObjectBases;
					for (uint32 Index = 0; Index < NumObjectBases && !FrameReader.IsError(); ++Index)
					{
						uint64 CellValue = 0;
						uint32 BaseSeq = 0;
						FrameReader << CellValue;
						FrameReader << BaseSeq;
						CurrentPayloadObjectBases.Add({FVersePredictsID{CellValue}, BaseSeq});
					}
				}
#endif
				Payload.Pos = FrameReader.Tell();
			}

#if WITH_ENGINE
			// An empty payload holds its server frame alone: there is nothing to apply, and the server didn't count it as built.
			if (!bDefinitionsOverStreams && !Payload.Data.IsEmpty() && Payload.Pos == Payload.Data.Num())
			{
				PredictsHooks::ClientOnPayloadReceived(this, CurrentPayloadServerFrame);
				CurrentPayload.Reset();
				continue;
			}
#endif // WITH_ENGINE

#if !UE_BUILD_SHIPPING
			// Counted here rather than per apply. A main chunk arrives as one non-empty payload, but every packet with no main-chunk data, such as
			// one carrying only OOB data, also queues an empty one, and a retried payload is applied later without being taken off the queue again.
			if (!Payload.Data.IsEmpty())
			{
				++PayloadsAppliedCount;
			}
#endif // !UE_BUILD_SHIPPING
		}

		FMemoryReader PayloadReader{CurrentPayload->Data};
		PayloadReader.Seek(CurrentPayload->Pos);
		const bool bCommitted = ClientHandleNetUpdate(PayloadReader);
		if (!bCommitted)
		{
			CurrentPayload->Pos = PayloadReader.Tell();
			return;
		}

		CurrentPayload.Reset();
#if WITH_ENGINE
		ClientEndRearmResyncWait();
		// On the RPC a payload is all the client gets, so its server frame says how far the server got.
		// On the data streams an empty section of the field stream and each record's own server frame do.
		if (!bDefinitionsOverStreams)
		{
			PredictsHooks::ClientOnPayloadReceived(this, CurrentPayloadServerFrame);
		}
#endif
	}
}

bool AVersePredictsClientConnection::ClientHandleNetUpdate(FArchive& Ar)
{
	PREDICTS_LOG_SCOPE(Verbose, NodeID(), "ClientHandleNetUpdate");
	check(NodeID().IsClient());
	check(ClientPendingUpdate);
	VersePredictsNet::FPendingClientUpdate& Pending = *ClientPendingUpdate;

	FRepContext RepContext;
	RepContext.Ar = &Ar;
	RepContext.CallerNode = NodeID();
	RepContext.ClientNode = NodeID();
	RepContext.ClientPendingUpdate = &Pending;
	PredictsHooks::PreReplication(RepContext);

	FRepContext ClientRepContext{RepContext};

	ClientRepContext.GetObjectField = [&](FVersePredictsID ObjectCellID, const FAnsiString& FieldName, VersePredictsNet::FValueRef& OutRef)
	{
		PREDICTS_LOG_SCOPE(VeryVerbose, NodeID(), "get field %ls.%s", *DebugStr(ObjectCellID), *FieldName);

		VersePredictsNet::FValueRef DestRef;
		RepContext.GetObjectField(ObjectCellID, FieldName, DestRef);
		check(DestRef.IsValid());

		VersePredictsNet::FValueRef& PendingRef = Pending.Fields.FindOrAdd(ObjectCellID).FindOrAdd(FieldName);
		if (!PendingRef.IsValid())
		{
			PendingRef.Prop = DestRef.Prop;
			PendingRef.Data = DestRef.Prop->AllocateAndInitializeValue();
		}
		check(PendingRef.IsValid());
		OutRef = PendingRef;
	};

	// Resolve again the headers whose objects were missing, before continuing from the saved read position.
	RepContext.ClientRetryPendingHeaders();
	const bool bDefinitionsRead = PredictsSerializeTopLevelLoadDefinitions(ClientRepContext);

	if (!bDefinitionsRead || !RepContext.ClientCommitDefinitions())
	{
		if (!bRetryScheduled)
		{
			const float RetryDelaySeconds = FMath::Max(0.0f, Verse::CVarPredictsClientLoadRetryDelaySeconds.GetValueOnAnyThread());
			bRetryScheduled = true;
			PredictsHooks::CallAfterDelay(RetryDelaySeconds, NodeID(), [WeakThis = MakeWeakObjectPtr(this)]
			{
				if (AVersePredictsClientConnection* This = WeakThis.Get())
				{
					This->bRetryScheduled = false;
					This->TryAdvancePayloadQueue();
				}
			});
		}
		return false;
	}

	// The payload's tombstones, cells and bindings are live from here on; the rest of it is read and applied without stopping.
	ReceivedFieldLayouts.Append(MoveTemp(Pending.FieldLayouts));
	ClientRepContext.ClientReceivedFieldLayouts = &ReceivedFieldLayouts;

	PredictsSerializeTopLevelLoadState(ClientRepContext);

#if WITH_ENGINE
	if (bDefinitionsOverStreams)
	{
		ClientDropSupersededObjectState(RepContext);
	}
#endif
	ApplyPendingClientUpdateTo(RepContext);
	RepContext.ClientReleaseClassPins();
#if WITH_ENGINE
	ClientApplyObjectBases(RepContext);
	ClientRetryPendingFields();
#endif
	Pending = {};
	return true;
}

bool AVersePredictsClientConnection::ApplyPendingFields(FRepContext& RepContext, FVersePredictsID SelfID, TMap<FAnsiString, VersePredictsNet::FValueRef>& PendingVars, uint64 ServerFrame)
{
	PREDICTS_LOG_SCOPE(VeryVerbose, NodeID(), "commit fields of %ls", *DebugStr(SelfID));

	/** Listeners may apply fields themselves, for example by the frame they belong to. Built in PendingVars order, which the write loop below relies on. */
	TArray<FPredictsReceivedField, TInlineAllocator<8>> ReceivedFields;
	if (PredictsHooks::ClientHasFieldsReceivedListener())
	{
		if (UObject* Object = RepContext.FindObjectWithID(SelfID))
		{
			for (auto& [FieldName, SrcRef] : PendingVars)
			{
				ReceivedFields.Add(FPredictsReceivedField{SrcRef.Prop, SrcRef.Data});
			}
			PredictsHooks::ClientOnFieldsReceived(this, *Object, ReceivedFields, ServerFrame);
		}
	}

	int32 FieldIndex = 0;
	bool bWroteAnyField = false;
	for (auto& [FieldName, SrcRef] : PendingVars)
	{
		check(SrcRef.IsValid());

		const bool bClaimed = ReceivedFields.IsValidIndex(FieldIndex) && ReceivedFields[FieldIndex].bClaimed;
		++FieldIndex;
		if (bClaimed)
		{
			PREDICTS_LOG(VeryVerbose, NodeID(), "`%s` applied by a listener", *FieldName);
			continue;
		}

		VersePredictsNet::FValueRef DestRef;
		RepContext.GetObjectField(SelfID, FieldName, DestRef);
		if (!DestRef.IsValid())
		{
			// A fields-received listener can invalidate the target before the stock write.
			PREDICTS_LOG(Verbose, NodeID(), "object was destroyed; skip writing fields");
			break;
		}

		PREDICTS_LOG(VeryVerbose, NodeID(), "commit `%s`", *FieldName);
		DestRef.Prop->CopyCompleteValue(DestRef.Data, SrcRef.Data);
		bWroteAnyField = true;
	}

	for (auto& [_, SrcRef] : PendingVars)
	{
		SrcRef.Prop->DestroyValue(SrcRef.Data);
		FMemory::Free(SrcRef.Data);
		SrcRef.Data = nullptr;
	}

	// A field a listener claimed was received too; the listener writes it itself.
	return bWroteAnyField || Algo::AnyOf(ReceivedFields, [](const FPredictsReceivedField& Field) { return Field.bClaimed; });
}

void AVersePredictsClientConnection::ApplyPendingClientUpdateTo(FRepContext& RepContext)
{
	PREDICTS_LOG_SCOPE(Verbose, NodeID(), "ApplyPendingClientUpdate");

	check(RepContext.ClientPendingUpdate);
	VersePredictsNet::FPendingClientUpdate& Pending = *RepContext.ClientPendingUpdate;

#if !UE_BUILD_SHIPPING
	TArray<FVersePredictsID> AppliedObjects;
	AppliedObjects.Reserve(Pending.Fields.Num());
#endif

	for (auto& [SelfID, PendingVars] : Pending.Fields)
	{
		[[maybe_unused]] const bool bAppliedAny = ApplyPendingFields(RepContext, SelfID, PendingVars, CurrentPayloadServerFrame);
#if !UE_BUILD_SHIPPING
		if (bAppliedAny)
		{
			AppliedObjects.Add(SelfID);
		}
#endif
	}

	for (const auto& [FuncID, FuncVal] : Pending.FuncCells)
	{
		RepContext.ClientAddFuncCell(FuncID, FuncVal);
	}

	for (FVersePredictsID DeadCellID : Pending.DeadCells)
	{
		ReceivedFieldLayouts.Remove(DeadCellID);
#if WITH_ENGINE
		PendingFields.Remove(DeadCellID);
		PendingRecords.Remove(DeadCellID);
		ReliableRecords.Remove(DeadCellID);
		LastReliableSeqs.Remove(DeadCellID);
		ObjectSequences.Remove(DeadCellID);
		ClientForgetMissingRecords(DeadCellID);
		UnframedFields.Remove(DeadCellID);
		AppliedFieldSerials.Remove(DeadCellID);
		IrrelevantRefFields.Remove(DeadCellID);
		if (bDefinitionsOverStreams && DeadCellID.Kind() == EPredictsKind::Object)
		{
			RemovedObjectCells.Add(DeadCellID, FPlatformTime::Seconds());
		}
#endif
	}

	{
		TArray<TFunction<void()>> Thunks = ::MoveTemp(Pending.PostReplicationThunks);
		PREDICTS_LOG_SCOPE(Verbose, NodeID(), "running %d post-replication thunk(s)", Thunks.Num());
		for (TFunction<void()>& Thunk : Thunks)
		{
			Thunk();
		}
	}

	check(RepContext.ClientOnFuncCellsApplied);
	RepContext.ClientOnFuncCellsApplied(Pending.FuncCells);

#if !UE_BUILD_SHIPPING
	if (VersePredictsTest::ClientOnPayloadApplied.IsBound())
	{
		int32 PayloadIndex = PayloadsAppliedCount;
#if WITH_ENGINE
		if (bDefinitionsOverStreams)
		{
			PayloadIndex = static_cast<int32>(FMath::Min<uint32>(CurrentPayloadFieldSerial, MAX_int32));
		}
#endif
		VersePredictsTest::ClientOnPayloadApplied.Broadcast(VersePredictsTest::FPayloadApplied{AppliedObjects, PayloadIndex, GetWorld(), NodeID()});
	}
#endif
}

void AVersePredictsClientConnection::Server_OnClientConnectionReady_Implementation()
{
#if !WITH_ENGINE
	TGuardValue DebugNetModeGuard{TestEnv::NodeID, FVersePredictsNode::Server()};
#endif
	PredictsHooks::OnClientConnectionReady(FVersePredictsNode::Server(), this);
}

void AVersePredictsClientConnection::Client_SendRuntimeErrorReport(VersePredictsNet::FClientErrorReport&& Report)
{
	TArray<uint8> Uncompressed;
	{
		FMemoryWriter Writer{Uncompressed};
		if (!PredictsSerializeClientErrorReport(Report, Writer))
		{
			return;
		}
	}

	const int32 UncompressedSize = Uncompressed.Num();
	Server_ReportRuntimeError(UncompressedSize, LZ4Compress(Uncompressed));
}

void AVersePredictsClientConnection::Server_ReportRuntimeError_Implementation(
	int32 UncompressedSize, const TArray<uint8>& CompressedPayload)
{
	// TODO: figure out whether or not we need to do something to cap the total # of bytes we
	//       read at the socket level (before we even get here), or if the engine already has
	//       some configurable limit on client->server RPC's, beyond net.MaxConstructedPartialBunchSizeBytes.

	PREDICTS_LOG(Verbose, NodeID(),
		"got client runtime error report (CompressedSize=%d, UncompressedSize=%d)",
		CompressedPayload.Num(), UncompressedSize);


	if (UncompressedSize <= 0)
	{
		PREDICTS_LOG(Warning, NodeID(),
			"rejecting client runtime error report with invalid UncompressedSize=%d", UncompressedSize);
		return;
	}

	const int32 MaxUncompressedSize = Verse::CVarPredictsClientErrorReportMaxUncompressedSize.GetValueOnAnyThread();
	if (UncompressedSize > MaxUncompressedSize)
	{
		PREDICTS_LOG(Warning, NodeID(),
			"rejecting client runtime error report (UncompressedSize=%d, Max=%d)",
			UncompressedSize, MaxUncompressedSize);
		return;
	}

	TArray<uint8> Decompressed;
	if (!LZ4Decompress(CompressedPayload, UncompressedSize, Decompressed))
	{
		PREDICTS_LOG(Warning, NodeID(),
			"rejecting malformed compressed client runtime error report (CompressedSize=%d, UncompressedSize=%d)",
			CompressedPayload.Num(), UncompressedSize);
		return;
	}

	VersePredictsNet::FClientErrorReport Report;
	{
		FMemoryReader Reader{Decompressed};
		if (!PredictsSerializeClientErrorReport(Report, Reader) || !Reader.AtEnd())
		{
			PREDICTS_LOG(Warning, NodeID(),
				"rejecting malformed client runtime error report payload (Size=%d)", Decompressed.Num());
			return;
		}
	}

	PredictsHooks::ReportClientRuntimeError(NodeID(), GetWorld(), ::MoveTemp(Report));
}

static TArray<uint8> LZ4Compress(const TArray<uint8>& InData)
{
	const int32 SourceSize = InData.Num();
	check(SourceSize);

	const int32 MaxCompressedSize = LZ4_compressBound(SourceSize);
	TArray<uint8> CompressedData;
	CompressedData.SetNumUninitialized(MaxCompressedSize);

	const int32 CompressedSize = LZ4_compress_default(
		reinterpret_cast<const char*>(InData.GetData()),
		reinterpret_cast<char*>(CompressedData.GetData()),
		SourceSize,
		MaxCompressedSize);
	check(CompressedSize > 0);

	CompressedData.SetNum(CompressedSize, EAllowShrinking::No);
	return CompressedData;
}

static bool LZ4Decompress(const TArray<uint8>& CompressedData, int32 UncompressedSize, TArray<uint8>& OutData)
{
	if (CompressedData.IsEmpty() || UncompressedSize <= 0)
	{
		return false;
	}

	OutData.SetNumUninitialized(UncompressedSize);

	const int32 DecompressedSize = LZ4_decompress_safe(
		reinterpret_cast<const char*>(CompressedData.GetData()),
		reinterpret_cast<char*>(OutData.GetData()),
		CompressedData.Num(),
		OutData.Num());

	if (DecompressedSize != UncompressedSize)
	{
		OutData.Reset();
		return false;
	}
	return true;
}
