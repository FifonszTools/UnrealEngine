// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#include "VersePredictsTypes.h"
#include "VersePredictsNetBreaker.h"
#include "VersePredictsNetTypes.h"
#include "VersePredictsSeqRanges.h"
#include "VersePredictsFieldCompression.h"
#include "VersePredictsFieldLayout.h"

#if WITH_ENGINE
#include "Net/DataReplication.h"
#else
#include "VersePredictsTesting.h"
#endif

#include "VersePredictsReplication.generated.h"

class FNetAnalyticsAggregator;

class FVersePredictsReplication
{
 public:
	explicit FVersePredictsReplication(FVersePredictsServerStats& InStats)
		: Stats(InStats)
	{
	}

	// server: schedules replication to clients
	VERSEPREDICTS_API void MarkDirty();

	VERSEPREDICTS_API void OnPlayerJoined(APlayerController* NetActor);
	VERSEPREDICTS_API void OnClientConnectionReady(AVersePredictsClientConnection* Connection);

	VERSEPREDICTS_API APlayerController* GetClientPlayer(FVersePredictsNode ClientNode);
	VERSEPREDICTS_API UNetConnection* GetClientConnection(FVersePredictsNode ClientNode);
	/** The client nodes of each parent connection: splitscreen players share theirs. */
	using FConnectionNodes = TArray<FVersePredictsNode, TInlineAllocator<2>>;
	const TMap<uint32, FConnectionNodes>& GetNodesByConnectionID() const { return NodesByConnectionID; }
#if WITH_ENGINE
	/** Server: calls Func with each open parent connection that has stream clients, and those clients. */
	void ServerForEachStreamConnection(TFunctionRef<void(UNetConnection& ParentConnection, const FConnectionNodes& Nodes)> Func) const;
#endif
	uint32 GetClientConnectionId(FVersePredictsNode ClientNode) const
	{
		return ClientNode.IsValid() && ClientNode.Value < VersePredictsNet::Config::MaxClients ? ConnectionIdByNode[ClientNode.Value] : 0;
	}
	VERSEPREDICTS_API bool HasClients();

	/**
	 * Server: stops replicating to ClientNode for the rest of its connection, after its circuit breaker tripped, and tells the client so.
	 * The node stays allocated until the player leaves; the last node of a data-stream connection closes the connection's streams.
	 */
	void ServerCutOffClient(FVersePredictsNode ClientNode, EClientCircuitBreakerTripReason Reason);

	/** Whether Connection is the one the server spawned for ClientNode. */
	bool IsClientConnection(FVersePredictsNode ClientNode, const AVersePredictsClientConnection* Connection) const;

	bool IsClientCutOff(FVersePredictsNode ClientNode) const;

	/**
	 * Server: the client reset its circuit breaker (a new round). A cut-off client gets a full resync, on a connection that tripped for overload
	 * only once it looked healthy for Verse.Predicts.NetBreaker.RearmHealthySeconds and never after a second overload trip; a client the server
	 * didn't cut off resets its own breaker.
	 */
	void ServerRequestRearm(FVersePredictsNode ClientNode);

#if WITH_ENGINE
	/** Server, after World's actors ticked: samples its stream connections due a sample, tracks the health of overloaded ones, and applies pending cut-offs and re-arms. */
	void ServerTickConnections(UWorld* World);

	/** Server: whether a whole payload, empty or not, went to Player within the last Seconds: see IVersePredictsModule::ServerSentPayloadWithin. */
	bool ServerSentPayloadWithin(const APlayerController& Player, double Seconds) const;
#endif

	template <typename FuncType>
	void ForEachReadyClient(FuncType&& Func)
	{
		for (const auto& [ClientNode, Client] : AllClients)
		{
			if (Client.IsValid() && Client.State > FClientInfo::EState::WaitForConnection)
			{
				Func(ClientNode);
			}
		}
	}

	bool IsKnownClientConnection(FVersePredictsNode NodeID);

#if !WITH_ENGINE
	void AddReferencedObjects(FReferenceCollector& Collector);
#endif

#if WITH_ENGINE
	/**
	 * Server, during the connection's send (any thread): whether the field lane of a client on ParentConnectionId has fields to send.
	 * A section without a field that is due counts as well.
	 */
	bool ServerHasFieldData(uint32 ParentConnectionId) const;

	/**
	 * Server, during the connection's send (any thread): writes as many waiting fields of the connection's clients as fit in MaxBytes
	 * into OutBytes, one section per client, and returns the number of sections written.
	 * A lane with no field waiting writes the section without a record that is due.
	 */
	int32 ServerWriteFieldPacket(uint32 ParentConnectionId, int32 MaxBytes, TArray<uint8>& OutBytes);

	/** Server, game thread: the delivery status of the oldest SectionCount field packet sections written for ParentConnectionId. */
	void ServerOnFieldPacketDelivery(uint32 ParentConnectionId, int32 SectionCount, bool bLost);
#endif

private:
	/** A record too large for one packet, written as parts over several packets from a copy of its values taken at one frame. */
	struct FFieldLaneGroup
	{
		uint32 Seq{0};
		uint64 ServerFrame{0};
		bool bFull{false};
		TArray<TPair<uint16, TArray<uint8>>> Values;
		int32 NextValue{0};
		/** Bytes of Values[NextValue] earlier parts carried: the next part continues the value from there. */
		int32 NextValueOffset{0};
		uint8 NextPartIndex{0};
		/** Nonzero when this is a lost record sent again: its original serial. Seq is then the lost record's. */
		uint32 ResendSerial{0};
		/** A queued frame's serial, taken when its values were: a value captured later always has the higher one. 0 takes one when written. */
		uint32 Serial{0};
		/** With ResendSerial: the newest record sent after the lost one that carries a field this one leaves out. */
		uint32 SupersededSeq{0};
		/** The field-stream copy of a record sent on the definitions stream: Seq and Serial were taken when it was, and it carries no values. */
		bool bOnReliableStream{false};
		/**
		 * When the oldest change a queued frame, or a record taken from coalesced changes, stands for was taken; also one a newer value replaced,
		 * since the client has had none of them. 0 for resends and field-stream copies.
		 */
		double QueuedAtSeconds{0.0};

		bool IsActive() const { return Seq != 0; }
	};

	/** One object's fields in a client's field lane, indexed by FClassFieldLayout wire index. */
	struct FFieldLaneObject
	{
		TBitArray<> DirtyFields;
		/** With Verse.Predicts.FieldLane.CoalesceFrames on: when the oldest change in DirtyFields was harvested, also one a newer value replaced; 0 until a pass stamps it. */
		double DirtySinceSeconds{0.0};
		/** The sequence number of the object's next record: the client tells a lost record by a gap. */
		uint32 NextSeq{1};
		/** A lost record with a lower sequence number needs no re-send: the client has a whole state sent after it. */
		uint32 ResyncSeq{0};
		/** A record was lost and every field was marked dirty again for this client; the record that carries them goes out full. */
		bool bFullRequested{false};
		/** The fields marked for the requested full record are in DirtyFields. */
		bool bFullHarvested{false};
		FFieldLaneGroup Group;
		/**
		 * Each replication pass's changes of the object, oldest first, each waiting to become Group (with Verse.Predicts.FieldLane.CoalesceFrames off).
		 * Seq is assigned then, except for resends and the field-stream copies of records sent on the definitions stream, which lead the queue.
		 */
		TArray<FFieldLaneGroup> QueuedFrames;
		/** Per wire index: the sequence number of the newest frame taken for sending that carries the field. */
		TArray<uint32> FieldLastSeq;
		bool bInSendOrder{false};

		void ClearDirtyFields()
		{
			DirtyFields.Init(false, DirtyFields.Num());
			DirtySinceSeconds = 0.0;
		}
	};

	/** One written record of an object; kept until its packet is acknowledged or lost. */
	struct FFieldLaneRecord
	{
		FVersePredictsID ObjectCellID;
		uint32 Seq{0};
		/** With Verse.Predicts.FieldLane.CoalesceFrames off: a record written whole keeps what it carried, to be sent again if its packet is lost. */
		bool bResendable{false};
		uint32 Serial{0};
		uint64 ServerFrame{0};
		uint32 SupersededSeq{0};
		bool bOnReliableStream{false};
		TArray<TPair<uint16, TArray<uint8>>> Values;
	};

	/**
	 * Latest-value field state of every stream client on one parent connection, harvested from its lead's dirty fields: written on the game
	 * thread by the replication pass and delivery callbacks, read and written by that connection's send.
	 */
	struct FFieldLane
	{
		TMap<FVersePredictsID, FFieldLaneObject> Objects;
		TArray<FVersePredictsID> SendOrder;
		TArray<FFieldLaneRecord> InFlight;
		int32 InFlightHead{0};
		uint32 NextSerial{1};
		/** The ServerFrame of the latest replication pass: every cached value is current as of it. */
		uint64 ServerFrame{0};
		/** The connection's lead, whose dirty fields the lane harvests. */
		int32 NodeID{FVersePredictsNode::InvalidID};
		/** Replication passes so far, and whether the latest one sends nothing to this client (Verse.Predicts.FieldLane.Debug.SkipPass*). */
		uint32 PassIndex{0};
		bool bSkippingPass{false};
		/**
		 * The latest replication pass had no record for the lane: the next send writes a section without one, which carries ServerFrame.
		 * A section with records reported lost before that send drops it.
		 */
		bool bEmptySectionDue{false};
		/** Objects whose lost record the send couldn't send again; the next replication pass asks for a full record of each. */
		TArray<FVersePredictsID> ObjectsNeedingFullRecord;
		FRandomStream SkipPassRandom{0x5EED};

		void MarkFieldDirty(FVersePredictsID ObjectCellID, uint32 FieldIndex);
		bool HasDirtyFields() const { return !SendOrder.IsEmpty(); }
	};

	/** One field packet in flight: how many of the lane's records it carried, and the bytes it took on the stream. */
	struct FFieldSection
	{
		int32 RecordCount{0};
		int32 Bytes{0};
	};

	/**
	 * The stream clients of one parent connection: splitscreen players share one copy of the state. Each player's first state is its own;
	 * after it, the lead's payloads and field lane carry the state of every player on the connection. Written and delivered like FFieldLane.
	 */
	struct FStreamConnection
	{
		/** The parent connection the entry was made for: Iris reuses connection IDs, so a new connection on a dead one's ID starts afresh. */
		TWeakObjectPtr<UNetConnection> NetConnection;
		FConnectionNodes Nodes;
		/** The earliest ready player still on the connection; invalid while none is ready. */
		FVersePredictsNode Lead{FVersePredictsNode::InvalidID};
		FFieldLane Lane;
		/** Every field packet in flight, oldest first. */
		TArray<FFieldSection> InFlight;
		int32 InFlightHead{0};
		/**
		 * Sections with records written so far, less the ones reported lost: what the client has received once no loss is left to report.
		 * A section without a record carries it, and a client that has received fewer takes nothing from that section.
		 */
		uint32 NumSectionsWithRecordsNotLost{0};

		/** Whether the connection carries its <predicts> streams (Verse.Predicts.NetBreaker.*). */
		UE::VersePredicts::Private::FPredictsNetBreaker NetBreaker;
		double NextHealthSampleSeconds{0.0};
		/** Verse.Predicts.Definitions.MaxEnqueuedBytes when the streams opened, which the definitions stream holds to. */
		int64 DefinitionsMaxEnqueuedBytes{0};
	};

	/** A parent connection that tripped for overload: what decides whether a breaker reset may give it its <predicts> streams back. */
	struct FOverloadedConnection
	{
		/** Iris reuses connection IDs: an entry of a dead connection doesn't apply to a new one on its ID. */
		TWeakObjectPtr<UNetConnection> NetConnection;
		/** A second overload trip is final for the connection, and so is a second initial sync the definitions stream couldn't take. */
		int32 NumTrips{0};
		int32 NumInitialSyncOverflows{0};
		/** Why it was last cut off: a player joining it is cut off for the same reason. */
		EClientCircuitBreakerTripReason Reason{EClientCircuitBreakerTripReason::ConnectionOverload};
		UE::VersePredicts::Private::FNetRearmHealth Health;
	};

	struct FClientInfo
	{
		/** In order: a client is replicated to only past WaitForConnection. */
		enum class EState
		{
			/** The client's circuit breaker tripped: nothing is replicated to it, and its ready RPC is ignored, until a reset re-arms it. Only its leaving frees the node. */
			CutOff,
			WaitForConnection,
			WaitForInitialSync,
			HadInitialSync
		};

		TWeakObjectPtr<APlayerController> Player;
		TWeakObjectPtr<AVersePredictsClientConnection> Connection;
		EState State;
		/** Replicated over the VersePredicts data streams instead of Client_ReceiveDataFromServer, on the streams of this parent connection. */
		bool bUsesStreams{false};
		uint32 ParentConnectionId{0};
		/** On the data streams: a payload of this client's own went out. */
		bool bSentOwnStreamState{false};
		/**
		 * On the data streams: the client had everything its connection's shared payloads build on, so they carry its state from then on.
		 * A client joins once nothing is left to send it that isn't left to send its lead.
		 */
		bool bJoinedSharedStreamState{false};
		EClientCircuitBreakerTripReason CutOffReason{EClientCircuitBreakerTripReason::ExecutionFailures};
		/** The cut-off waits for the replication pass to end; what the pass still has for the client is dropped. */
		bool bCutOffPending{false};
		/** The client reset its breaker: it is re-armed once Verse.Predicts.CircuitBreaker.MinRearmIntervalSeconds and its connection allow. */
		bool bRearmRequested{false};
		bool bRearmWaitLogged{false};
		/** Re-armed onto a connection whose streams were closed: they reopen once the client says its own copies are gone. */
		bool bReopenStreamsOnReady{false};
		double LastRearmSeconds{-1.0};
		/**
		 * When a whole payload last went to the client, empty or not, on its net driver's clock.
		 * A stream connection's lead stands for its players.
		 */
		double LastPayloadSeconds{0.0};

		bool IsValid() const { return Player.IsValid() && Connection.IsValid(); }
	};

	struct FOutgoingPayload
	{
		FVersePredictsNode Node;
		VersePredictsNet::FChunk Chunk;
		VersePredictsNet::FChunk OOBChunk;
		/** On the data streams: for this client only, until it joins its connection's shared state; every other payload reaches each player on the connection. */
		bool bAddressed{false};
		bool IsEmpty() const { return Chunk.Data.IsEmpty() && OOBChunk.Data.IsEmpty(); }
	};

	/** The owning server state's counters; the server state outlives this object. */
	FVersePredictsServerStats& Stats;

	TArray<FOutgoingPayload> OutgoingPayloads;
	bool bReplicating{false};
	/**
	 * Something was marked dirty since the last pass that built payloads.
	 * A pass without it builds none.
	 */
	bool bMarkedDirty{false};
	bool bAllClientsHadInitialSync{true};
	TMap<FVersePredictsNode, FClientInfo> AllClients;
	TMap<uint32, FConnectionNodes> NodesByConnectionID;
	uint32 ConnectionIdByNode[VersePredictsNet::Config::MaxClients] = {};
	VersePredictsNet::FNodeSet FreeClientIDs = [] {
		VersePredictsNet::FNodeSet S;
		S.SetAll(true);
		S.Remove(FVersePredictsNode::Server());
		return S;
	}();

#if WITH_ENGINE
	/** The game NetDriver's net analytics aggregator holding this runtime's "VersePredicts.ServerStats" data holder. A new aggregator, from a new NetDriver or from analytics re-enabled on the same one, registers again. Stays unset while the data name is disabled, so a later join retries after a config hotfix. */
	TWeakPtr<FNetAnalyticsAggregator> GameNetDriverAnalytics;
	void TryRegisterNetAnalytics(UWorld* World);
#endif

	FClientInfo* FindClientForPlayer(APlayerController*);
	/** Queues the next replication pass, Verse.Predicts.ReplicationDelaySeconds from now, unless one is queued. */
	void ScheduleReplicationPass();
	void ServerReplicateToClients();
	void ServerWriteOneOutgoingPayloadChunk(FArchive&, FOutgoingPayload&);
	void ServerMakeOutgoingPayload(FOutgoingPayload&, VersePredictsNet::FReplicationContext&);
#if WITH_ENGINE
	/** Queues the whole payload on the client's definitions stream; true if there was anything to send. */
	bool ServerSendToStreams(FOutgoingPayload&);

	/**
	 * Sends Client, which the pass has nothing for, a payload that carries the server frame and no state.
	 * On the RPC it holds only its frame, and on the data streams it is a section without a record on the connection's field lane.
	 * It goes once the client had no payload of any kind for Verse.Predicts.EmptyPayloadAfterSeconds.
	 * Nothing without Verse.Predicts.SendEmptyPayloads or a world tick driver's frame.
	 */
	void ServerSendEmptyPayload(FVersePredictsNode Node, FClientInfo& Client);

	/** The elapsed time of the net driver Client's player is on, 0 without one. */
	static double GetNetSeconds(const FClientInfo& Client);

	/** The streams Client replicates over, and their field lane; null for an RPC client. */
	FStreamConnection* FindStreamConnection(const FClientInfo& Client);
	FFieldLane* FindFieldLane(const FClientInfo& Client);

	/** Gives every stream connection without a ready lead the earliest ready player on it. */
	void ServerAssignStreamLeads();

	/** A stream client that joined its connection's shared state and isn't its lead: the lead's payloads carry its state. */
	bool IsStreamFollower(FVersePredictsNode Node, const FClientInfo& Client);

	/** After the pass: each follower is left with what its lead still has to send, so it can take over as lead with nothing missed. */
	void ServerMatchFollowersToLeads(VersePredictsNet::FReplicationContext& RepContext);
	void ServerEnqueueDefinitionsOrClose(FClientInfo& Client, FVersePredictsNode Node, TArray64<uint8>&& Framed);

	/** Moves the lane's dirty fields whose encoded value is above Verse.Predicts.FieldLane.MaxInlineValueBytes onto the lead's definitions stream. */
	void ServerSendOversizeFields(FClientInfo& Lead, FFieldLane& Lane);

	/** With Verse.Predicts.FieldLane.CoalesceFrames off: moves the lane's dirty fields, with their values as of this pass, into a new queued frame of each object stamped NowSeconds. */
	void ServerQueueFieldFrames(FFieldLane& Lane, double NowSeconds);
	/** With Verse.Predicts.FieldLane.CoalesceFrames on: stamps the changes the pass harvested, so the network circuit breaker sees how long they wait. */
	void ServerStampCoalescedFieldChanges(FFieldLane& Lane, double NowSeconds);

	/**
	 * Writes one record of ObjectCellID's Entries under GivenSerial, or a new serial of Lane when it is 0, and returns the serial written.
	 * ServerFrame and PartIndex are written only with EFieldRecordFlags::OwnServerFrame.
	 */
	uint32 ServerWriteFieldRecord(FFieldLane& Lane, FVersePredictsID ObjectCellID, uint32 Seq, VersePredictsNet::EFieldRecordFlags Flags, uint64 ServerFrame, uint8 PartIndex, TConstArrayView<VersePredictsNet::FFieldRecordEntry> Entries, FArchive& Writer, uint32 GivenSerial = 0, uint32 SupersededSeq = 0);

	/**
	 * Writes the field-lane section of a stream client's definitions payload and fills OutObjectsWithHeader: every object whose header the
	 * payload carries gets its whole state on the field lane next, and the section tells the client the field-lane record it follows on from.
	 * For a follower's first state the lane's next record of each object is full, as the connection's other players lose the frames it drops.
	 */
	void ServerWriteObjectsWithHeader(FClientInfo& Client, VersePredictsNet::FReplicationContext& RepContext, UE::Net::FNetBitArray& OutObjectsWithHeader, FArchive& Writer);

	/** A record of the object was lost: marks every field dirty again for the client, so the next record carries them all and the client's state is whole again. */
	void ServerRequestFullRecord(FFieldLane& Lane, FVersePredictsID ObjectCellID, FFieldLaneObject& Object);

	/** A resendable record was lost: queues what it carried ahead of the object's newer frames, under its own sequence number and serial. */
	void ServerQueueResend(FFieldLane& Lane, FFieldLaneObject& Object, FFieldLaneRecord&& Record);

	/** Moves the lead RepContext.ClientNode's sendable dirty object fields into its connection's field lane, and adds the ones whose value must be encoded this pass to OutToEncode. */
	void ServerHarvestFieldLane(FClientInfo& Client, VersePredictsNet::FReplicationContext& RepContext, TSet<TPair<FVersePredictsID, uint32>>& OutToEncode);

	/** Encodes the current value of each (object, field index) into FieldValueCache. */
	void ServerEncodeFieldValues(VersePredictsNet::FReplicationContext& RepContext, const TSet<TPair<FVersePredictsID, uint32>>& ToEncode);

	void ServerForgetDeadFieldLaneCells(const TSet<FVersePredictsID>& DeadCells);
	FClientInfo* FindStreamClient(FVersePredictsNode Node);

	/** Writes the waiting records of Lane that fit in Packet; returns how many it wrote. */
	int32 ServerWriteLaneRecords(FFieldLane& Lane, VersePredictsNet::FFieldPacketWriter& Packet);

	/** The delivery status of the oldest RecordCount records written for Lane. */
	void ServerOnLaneDelivery(FFieldLane& Lane, int32 RecordCount, bool bLost);

	/** Takes Node off its connection; a lead leaving hands the connection to the next ready player on the next pass. */
	void ServerForgetStreamNode(FVersePredictsNode Node);

	/** Feeds Connection's health to its FPredictsNetBreaker; true when it tripped and its players are to be cut off. */
	bool ServerSampleStreamConnection(FStreamConnection& Connection, double NowSeconds);

	/** Seconds since the oldest values still queued in Lane were taken; 0 with nothing queued. */
	static double ServerGetFieldLagSeconds(const FFieldLane& Lane, double NowSeconds);

	/** Cuts off every player of Connection for overload once the replication pass ends, and counts the trip against the connection. */
	/** Reason is ConnectionOverload or InitialSyncOverflow. */
	void ServerQueueOverloadCutOff(uint32 ParentConnectionId, FStreamConnection& Connection, EClientCircuitBreakerTripReason Reason);
	void ServerApplyPendingCutOffs();

	/**
	 * Re-arms a client that requested it and starts its resync; false while it must wait: for the re-arm interval, for its connection to look healthy
	 * after an overload trip, or for the connection's old streams to finish closing. Joining streams its connection already has never waits on health.
	 */
	bool ServerTryRearm(FVersePredictsNode ClientNode, FClientInfo& Client);

	/** Whether the breaker may trip in World: Verse.Predicts.NetBreaker.Mode 2, cut-offs on, and not a vkedit session. */
	static bool CanNetBreakerCutOff(const UWorld* World);

	/** Server: whether NetConn's parent connection carries splitscreen players, or carried them since it opened, while Verse.Predicts.EnableWithSplitScreen is off. */
	bool ServerIsSplitScreenConnection(UNetConnection* NetConn);

	/** Server: parent connections that carried splitscreen players. Their players get no <predicts> until they close. */
	TSet<TWeakObjectPtr<UNetConnection>> SplitScreenConnections;

	/** Server: parent connections that tripped for overload, until they close. */
	TMap<uint32, FOverloadedConnection> OverloadedConnections;
	TArray<FVersePredictsNode> PendingCutOffs;

	/** Server: the stream clients of each parent connection. */
	TMap<uint32, FStreamConnection> StreamConnections;

	/** Server: the encoded current value of each <predicts> field the field lane sends, per object cell and wire index. Read-only during connection sends. */
	TMap<FVersePredictsID, TMap<uint32, TArray<uint8>>> FieldValueCache;

	/** Server: what field packets are written and compressed in, shared by every connection's send; freed when the last stream client leaves. */
	VersePredictsNet::FFieldPacketWriterBuffers FieldPacketWriterBuffers;
#endif
	void ServerRemoveStaleClients();
	/** What a stale client and a cut-off one have in common: no payload, relevancy, dirty state or stream slot of theirs is left. */
	void ServerDetachClients(const VersePredictsNet::FNodeSet& Nodes);
	int AllocClientID()
	{
		const FVersePredictsNode NewClient = FreeClientIDs.First();
		checkf(NewClient.IsClient(), TEXT("VersePredicts: exceeded max clients"));
		FreeClientIDs.Remove(NewClient);
		return NewClient;
	}
};

UCLASS(MinimalAPI)
class AVersePredictsClientConnection final : public AActor
{
	GENERATED_BODY()

public:
	AVersePredictsClientConnection();

	UFUNCTION(Client, Reliable)
	void Client_ReceiveDataFromServer(const TArray<uint8>& Data);

	UFUNCTION(Server, Reliable)
	void Server_ReportRuntimeError(int32 UncompressedSize, const TArray<uint8>& CompressedPayload);

	void Client_SendRuntimeErrorReport(VersePredictsNet::FClientErrorReport&& Report);

	/** The client's circuit breaker tripped for Reason (an EClientCircuitBreakerTripReason): the server stops replicating to it. */
	UFUNCTION(Server, Reliable)
	void Server_OnCircuitBreakerTripped(uint8 Reason);

	/** The client reset its circuit breaker after a trip it reported, or while cut off: the server decides whether to re-arm it with a full resync. */
	UFUNCTION(Server, Reliable)
	void Server_RequestCircuitBreakerReset();

	/** The server didn't cut the client off for its trip, so the client's reset is its own, as without cut-offs. */
	UFUNCTION(Client, Reliable)
	void Client_ResetCircuitBreaker();

	/**
	 * Client: stops applying the server's <predicts> data until a re-arm, and drops everything received so far.
	 * Not safe while a payload is being applied, so a trip during one defers it.
	 */
	void ClientStopApplyingServerData();

	/** Client: the server re-armed it: requests a full resync on a fresh client state, as a new connection would. */
	void ClientRestartAfterRearm();

	bool IsServerCutOff() const { return (ServerCutOffCount & 1U) != 0U; }
	/** Returns the last server cut-off reason, or ConnectionOverload for an unknown value. */
	EClientCircuitBreakerTripReason GetServerCutOffReason() const;
	/** The server's cut-off count, stamped on what it sends the client, and the count the client last acted on, which what it applies must carry. */
	uint32 GetServerCutOffCount() const { return ServerCutOffCount; }
	uint32 GetAppliedServerCutOffCount() const { return AppliedServerCutOffCount; }
	/** Client: re-armed, and the resync hasn't applied yet. The client state counts as tripped until it has, so Cadence doesn't predict without <predicts> data. */
	bool IsAwaitingRearmResync() const { return bAwaitingRearmResync; }

#if WITH_ENGINE
	/** Notifies the client of the <predicts> cut-off and its reason. */
	void Server_CutOff(EClientCircuitBreakerTripReason Reason);
	/** Signals the client to request a fresh <predicts> sync. */
	void Server_Rearm();
	/**
	 * One payload from the predicts definitions stream: applies a definitions payload's OOB section now and queues its main section, or takes a
	 * fields payload's records. A payload every player on the connection gets counts in the stats of one of them only.
	 */
	void ClientReceiveDefinitions(TConstArrayView64<uint8> Payload, bool bCountStats);

	/** Whether a newer server state of the object is on its way: see IVersePredictsModule::ClientIsStateInFlight. */
	bool ClientIsObjectStateInFlight(FVersePredictsID ObjectCellID) const;

	/**
	 * This client's field records, up to the end-of-records cell: applies what resolves and keeps the rest pending.
	 * bFromDefinitions for a fields payload of the definitions stream.
	 * With bCountStats, WireBytes are the bytes received that the stats count.
	 * EmptyPayloadServerFrame is the server frame of a section without a record, reported as a payload's frame, and 0 for any other.
	 */
	void ClientReceiveFields(FArchive& Reader, bool bCountStats, bool bFromDefinitions, int64 WireBytes = 0, uint64 EmptyPayloadServerFrame = 0);

	/** Client: the server said this player has everything the connection's shared definitions build on; they apply to it from then on. */
	bool bJoinedSharedState{false};
#endif

	virtual void OnRep_Owner() override;

	void Server_SetNodeID(FVersePredictsNode NodeID);
	FVersePredictsNode NodeID() const { return FVersePredictsNode{RawNodeID}; }

	VersePredictsNet::FClientObjectRelevancy* ClientObjectRelevancy{nullptr};
	/** The owning client node's counters; set and cleared with ClientObjectRelevancy. */
	FVersePredictsClientStats* ClientStats{nullptr};
	/** The owning client node's state of the payload being loaded; set and cleared with ClientObjectRelevancy. */
	VersePredictsNet::FPendingClientUpdate* ClientPendingUpdate{nullptr};

	UFUNCTION()
	void OnRep_NodeID();

	UFUNCTION()
	void OnRep_ServerCutOff();

	bool IsStale() const { return State == EState::Stale; }
	/** Client: data already received stops applying the moment the server cut the client off, before the connection drops it. */
	bool ShouldApplyServerData() const { return State != EState::Stale && !IsServerCutOff(); }

	void MarkStale()
	{
		ClientObjectRelevancy = nullptr;
		ClientStats = nullptr;
		ClientPendingUpdate = nullptr;
		State = EState::Stale;
	}

	void DebugAssertNoStagedFields(bool bExpectPendingPayload) const
	{
		checkf(!ClientPendingUpdate || ClientPendingUpdate->Fields.IsEmpty(), TEXT("Client has pending predicts fields"));

		checkf(CurrentPayload.IsSet() == bExpectPendingPayload,
			TEXT("Unexpected pending payload state: expected %d, got %d"), bExpectPendingPayload, CurrentPayload.IsSet());
	}

private:
	enum class EState
	{
		Connecting,
		Connected,
		Stale,
	};

	void TryRequestInitialSyncFromServer();
#if WITH_ENGINE
	/** Client: the re-arm's resync applied, or never came; Cadence may predict on the new client state. */
	void ClientEndRearmResyncWait();
#endif
	EState State{EState::Connecting};

	UFUNCTION(Server, Reliable)
	void Server_OnClientConnectionReady();

	UPROPERTY(ReplicatedUsing=OnRep_NodeID)
	int32 RawNodeID{FVersePredictsNode::InvalidID};

	/**
	 * Counts the server's cut-offs and re-arms of this client, odd while it is cut off: a latest-value property, so it doesn't wait behind the backlog
	 * that may have caused the cut-off, and a re-arm that replicates together with the cut-off before it still shows.
	 */
	UPROPERTY(ReplicatedUsing=OnRep_ServerCutOff)
	uint32 ServerCutOffCount{0};
	/** Replicated EClientCircuitBreakerTripReason for the last cut-off, retained across re-arms. */
	UPROPERTY(Replicated)
	uint8 ServerCutOffReason{0};
	/** Client: the count it last acted on. */
	uint32 AppliedServerCutOffCount{0};
	/** Client: a request for its initial sync waits for the connection's old <predicts> streams to finish closing. */
	bool bInitialSyncRetryScheduled{false};
	bool bAwaitingRearmResync{false};

	VersePredictsNet::FChunk PendingPayload;
	VersePredictsNet::FChunk PendingOOBPayload;

	/** The payload being loaded. Kept until it commits, even when the reader has reached its end. */
	TOptional<VersePredictsNet::FChunk> CurrentPayload;
	uint64 CurrentPayloadServerFrame{0};
	TIndirectArray<TArray<uint8>> QueuedCompressedPayloads;
	bool bRetryScheduled{false};

	/** Client: the server's field layout of each class, per Class cell. */
	TMap<FVersePredictsID, VersePredictsNet::FReceivedFieldLayout> ReceivedFieldLayouts;

	// reads one chunk from the archive into the given pending buffer and sets `bOutIsComplete` when the last chunk
	// has been received (data is ready to decompress). returns `false` if the chunk doesn't continue the pending one
	// or doesn't fit in the packet; the pending buffer is then left as it was.
	static bool ReadOnePayloadChunk(FArchive& NetAr, VersePredictsNet::FChunk& PendingChunk, bool& bOutIsComplete);

#if WITH_ENGINE
	/** A received field value that can't be applied yet. */
	struct FPendingField
	{
		uint64 ServerFrame{0};
		uint32 Serial{0};
		TArray<uint8> Bytes;
	};

	/**
	 * The received, unapplied records of one object merged into one: each field's newest value, and which records they came from.
	 * Records that follow each other with no gap merge into the server's state at the newest one's frame.
	 */
	struct FPendingRecords
	{
		TMap<uint32, FPendingField> Fields;
		uint64 ServerFrame{0};
		/** 0 while only records outside the sequence (large values on the definitions stream, resends) are merged. */
		uint32 FirstSeq{0};
		uint32 LastSeq{0};
		/** The newest record is a part of one too large for a packet, and its other parts haven't arrived yet. */
		bool bWaitingForParts{false};
		uint8 NextPartIndex{0};
		/** When the records started waiting for a missing record or a full one to make the object's state whole; 0 while not waiting. */
		double HeldSinceSeconds{0.0};
		/** The newest full record merged: no record before it can be missing. */
		uint32 LastFullSeq{0};
		/** The field whose value the newest part split, INDEX_NONE if none, and the bytes received of it so far. */
		int32 PartialFieldIndex{INDEX_NONE};
		uint32 PartialSerial{0};
		TArray<uint8> PartialBytes;
		/** Records whose field-stream copy arrived while their values, sent on the definitions stream, haven't: the state isn't whole until they do. */
		TArray<uint32, TInlineAllocator<2>> AwaitingReliableSeqs;

		void ForgetPartialValue()
		{
			PartialFieldIndex = INDEX_NONE;
			PartialBytes.Reset();
		}
	};

	/** Client: the unapplied records of each object, until the object, its first state and all parts of its newest record are here. */
	TMap<FVersePredictsID, FPendingRecords> PendingRecords;

	/** A record received on the definitions stream (EFieldRecordFlags::OnReliableStream) whose field-stream copy hasn't been merged yet. */
	struct FReliableRecord
	{
		uint64 ServerFrame{0};
		uint32 Serial{0};
		TMap<uint32, TArray<uint8>> Fields;
	};
	/** Client: per object, such records by sequence number. */
	TMap<FVersePredictsID, TMap<uint32, FReliableRecord>> ReliableRecords;
	/** Client: per object, the newest reliable record received; they arrive in sequence order. */
	TMap<FVersePredictsID, uint32> LastReliableSeqs;

	/** Merges the values of the object's reliable record Seq into its pending records, a value at a time by serial, and stops waiting for it. */
	void ClientMergeReliableRecord(FVersePredictsID ObjectCellID, uint32 Seq);
	/** Merges the object's reliable records up to Seq: a full record or a whole state at Seq leaves nothing to wait for before it. */
	void ClientMergeReliableRecordsUpTo(FVersePredictsID ObjectCellID, uint32 Seq);

	/** Client: the newest applied record of an object, and the server frame it is a state of. */
	struct FObjectSequence
	{
		uint32 LastSeq{0};
		uint64 ServerFrame{0};
	};

	/** Client: per object cell, from the definitions payload that carried the object's state with its header. */
	TMap<FVersePredictsID, FObjectSequence> ObjectSequences;

	/** Client: record sequence numbers an object skipped and the server may still send again; the object's state is incomplete until none are left. */
	TMap<FVersePredictsID, UE::VersePredicts::FSeqRanges> MissingRecordSeqs;

	/** Client: per object, the newest record number received or known to be missing; every number up to it is received or in MissingRecordSeqs. */
	TMap<FVersePredictsID, uint32> HighestKnownRecordSeqs;

	/** Client: every record number up to LastSeq is accounted for; the ones neither received nor already known go missing. */
	void ClientAccountRecordsUpTo(FVersePredictsID ObjectCellID, uint32 LastSeq, bool bLastReceived);

	/** Client: a retry of the held records is scheduled for when the longest hold runs out, in case no packet arrives before. */
	bool bHeldRecordsRetryScheduled{false};

	/** Client: objects a part of whose record was lost, with the newest such record; only a full record makes their state whole again. */
	TMap<FVersePredictsID, uint32> ObjectsAwaitingFullRecord;

	/**
	 * Client: per object whose state was incomplete, the values applied since without a server frame.
	 * Listeners keep the server's state from framed values only, so the frame that makes the state whole again hands these over with it.
	 */
	TMap<FVersePredictsID, TMap<uint32, FPendingField>> UnframedFields;
	void ClientNoteSkippedRecords(FVersePredictsID ObjectCellID, uint32 FirstSkipped, uint32 LastSkipped);
	void ClientForgetMissingRecords(FVersePredictsID ObjectCellID);

	/** Client: values that reference an object this client can't resolve yet, per object cell and wire index. */
	TMap<FVersePredictsID, TMap<uint32, FPendingField>> PendingFields;

	/** Client: the field-lane section of the current definitions payload, applied with it. */
	uint32 CurrentPayloadFieldSerial{0};
	TArray<TPair<FVersePredictsID, uint32>> CurrentPayloadObjectBases;

	/** Client: the record serial of the value last applied to each field, per object cell and wire index. */
	TMap<FVersePredictsID, TMap<uint32, uint32>> AppliedFieldSerials;

	/**
	 * Client: applied field values holding a null reference to an irrelevant object, applied again once an object becomes relevant.
	 * The definitions stream that says so can arrive after the server's re-send of the value.
	 */
	TMap<FVersePredictsID, TMap<uint32, FPendingField>> IrrelevantRefFields;

	/**
	 * Client: object cells the server removed, with when the removal was applied; a field packet sent before the removal can arrive after it.
	 * Packets are processed in order, so an entry is forgotten once it is older than any packet still in flight could be.
	 */
	TMap<FVersePredictsID, double> RemovedObjectCells;
	double NextRemovedObjectCellsPruneSeconds{0.0};
	void ClientPruneRemovedObjectCells(double NowSeconds);

	bool bDefinitionsOverStreams{false};

	/** Applies the fields of one object that resolve now and removes them from Fields. */
	void ClientApplyFields(VersePredictsNet::FReplicationContext& RepContext, FVersePredictsID ObjectCellID, TMap<uint32, FPendingField>& Fields);
	void ClientRetryPendingFields();

	/** Merges one received record's sequence into the object's pending records; false when the record is older than what the client has, and is skipped. */
	bool ClientMergeRecord(FVersePredictsID ObjectCellID, uint32 Seq, VersePredictsNet::EFieldRecordFlags Flags, uint64 ServerFrame, uint8 PartIndex, uint32 SupersededSeq);

	/** Applies an object's pending records once the object's state is whole, with their frame; true when applied. */
	bool ClientApplyPendingRecords(VersePredictsNet::FReplicationContext& RepContext, FVersePredictsID ObjectCellID, FPendingRecords& Pending);

	/** Drops the field values of the current definitions payload's objects that a newer field record already applied. */
	void ClientDropSupersededObjectState(VersePredictsNet::FReplicationContext& RepContext);

	/** After the current definitions payload applied: its objects' state is whole at the record each follows on from. */
	void ClientApplyObjectBases(VersePredictsNet::FReplicationContext& RepContext);
#endif

	// stops reading the server's data stream after data that doesn't continue it or doesn't decompress, and trips
	// the client's circuit breaker.
	void ClientHandleDataStreamDesync();

	/** Returns true only after the current payload commits. */
	bool ClientHandleNetUpdate(FArchive& Ar);
	/** Applies a relevancy section; false when it doesn't decompress. */
	bool ClientApplyOOBData(VersePredictsNet::FChunk& CompressedOOB);
	void ClientQueuePayload(TArray<uint8>&& CompressedPayload);
	void TryAdvancePayloadQueue();
	void ApplyPendingClientUpdateTo(VersePredictsNet::FReplicationContext&);

	/** Hands one object's pending field values to the fields-received listeners with ServerFrame, writes the fields they didn't claim, and frees the pending values. Returns whether any field was written or claimed. */
	bool ApplyPendingFields(VersePredictsNet::FReplicationContext&, FVersePredictsID SelfID, TMap<FAnsiString, VersePredictsNet::FValueRef>& PendingVars, uint64 ServerFrame);

#if WITH_ENGINE
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
#endif

#if !UE_BUILD_SHIPPING
	friend FVersePredictsReplication;

	// Reliable-RPC payload index passed to the VersePredictsTest::ServerOnPayloadBuilt delegate. Counts payloads with a main chunk, as the client does.
	int32 PayloadsBuiltCount{0};
	// Reliable-RPC payload index passed to the VersePredictsTest::ClientOnPayloadApplied delegate. Counts payloads with a main chunk, as the server does.
	int32 PayloadsAppliedCount{0};
#endif
};
