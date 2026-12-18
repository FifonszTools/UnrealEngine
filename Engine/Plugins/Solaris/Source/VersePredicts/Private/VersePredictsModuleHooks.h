// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "VersePredictsTypes.h"
#include "VersePredictsNetTypes.h"
#include "VersePredictsTransport.h"

class AVersePredictsClientConnection;
class UNetConnection;
class UWorld;
struct FAnalyticsEventAttribute;

struct PredictsHooks
{
#if WITH_ENGINE
	/// Appends the server counters, plus the `<predicts>` function and var counts declared by the still-loaded UVerseClasses of every object the server registered since the module started, inherited ones included and a var <override> not counted again (so an unpublished VK Edit session reports its surface too), then resets the counters. Registration waits for a player join, so a game NetDriver restarted before players connect (a forked server) sends nothing and the final one reports everything counted since, level load included. The class counts are not reset: a process that runs several NetDrivers reports them again.
	static void ServerAppendNetAnalytics(TArray<FAnalyticsEventAttribute>& OutAttributes);

	/** Client: the live predicts connection of NodeID whose net connection is ParentConnection or one of its splitscreen children, or nullptr. */
	static AVersePredictsClientConnection* ClientFindStreamConnection(const UNetConnection& ParentConnection, int32 NodeID);
	/** Every live client connection whose player is on ParentConnection. */
	static void ClientForEachStreamConnection(const UNetConnection& ParentConnection, TFunctionRef<void(AVersePredictsClientConnection&)> Func);
#endif
	static void OnClientConnectionReady(FVersePredictsNode CallerNode, AVersePredictsClientConnection* Connection);
	static void CallAfterDelay(float Delay, FVersePredictsNode NodeID, TFunction<void()> Func);
	static void RemoveStaleClients(VersePredictsNet::FNodeSet DeadNodes);
	static void PreReplication(VersePredictsNet::FReplicationContext& RepContext);
	static void PostReplication(VersePredictsNet::FReplicationContext& RepContext);
	static void ReportClientRuntimeError(
		FVersePredictsNode ClientNode,
		UWorld* World,
		VersePredictsNet::FClientErrorReport&& Report);
	static bool ClientHasFieldsReceivedListener();
	/// Trips the client node's circuit breaker for as long as its connection lasts after that connection stopped reading a server data stream it can no longer follow, and reports it to the server.
	static void ClientOnDataStreamDesync(FVersePredictsNode ClientNode);
	/** Client: the server stopped replicating to ClientNode, so its circuit breaker trips for ConnectionOverload unless it already has. */
	static void ClientOnServerCutOff(FVersePredictsNode ClientNode);
	/** Client: the server re-armed ClientNode after a breaker reset, perhaps after a cut-off the client never saw: Connection restarts its sync on a fresh client state with an untripped breaker. */
	static void ClientOnServerRearm(FVersePredictsNode ClientNode, AVersePredictsClientConnection& Connection);
	/** Counts the closure and records the reason for each player sharing the connection. */
	static void ServerOnConnectionClosed(UNetConnection& Connection, EPredictsConnectionCloseReason Reason);
	/** Client: the server didn't cut ClientNode off for its reported trip, so its circuit breaker reset is its own. */
	static void ClientResetOwnCircuitBreaker(FVersePredictsNode ClientNode);
	/** Client: unbinds any currently bound object re-entering scope that is already destroyed (including garbage outer). */
	static void ClientOnObjectsReenteringScope(FVersePredictsNode ClientNode, TConstArrayView<FVersePredictsID> ObjectCellIDs);
	static double ClientExecutionTimeRemaining(FVersePredictsNode ClientNode);
	/** Whether World runs a vkedit session, where a network trip only logs. */
	static bool IsVkEditWorld(const UWorld* World);
	/** Server: forgets what each of Nodes still has to be sent and its relevancy, as for a client that left, while keeping the nodes allocated. */
	static void ServerUnlinkClients(VersePredictsNet::FNodeSet Nodes);
	static void ClientOnFieldsReceived(const UObject* WorldContext, UObject& Object, TArrayView<FPredictsReceivedField> Fields, uint64 ServerFrame);
	/**
	 * Client: reports a payload that was taken in to IVersePredictsModule::ClientOnPayloadReceived.
	 * Nothing is reported for a ServerFrame of 0.
	 */
	static void ClientOnPayloadReceived(const UObject* WorldContext, uint64 ServerFrame);

	/** Each field IVersePredictsModule::RegisterNativeReplicatedField registered for Class or a super class, a subclass's registration first. */
	static void ForEachNativeReplicatedField(const UClass& Class, TFunctionRef<void(const FAnsiString& FieldName, FName PropertyName, bool bIncludeInFullState)> Func);

	/** Server: marks every field in ObjectCellID's full state dirty for one client. Used when a lost packet is reported and we need to resynchronize lost data. */
	static void ServerMarkAllFieldsDirty(FVersePredictsNode ClientNode, FVersePredictsID ObjectCellID);

	/** Server: what each client still has to be sent, and its pending relevancy changes; nullptr when this process isn't a predicts server. */
	static const VersePredictsNet::FDirtyCells* ServerDirtyCells();
	static const VersePredictsNet::FNetRelevancyState* ServerNetRelevancy();

	/** The server's replication, or nullptr when this process isn't a predicts server or has no clients yet. */
	static class FVersePredictsReplication* GetServerReplication();

#if !UE_BUILD_SHIPPING
	/** One VERSEPREDICTSSTATS line: the side, the node id and each counter of Stats as Name=number, separated by '|'. */
	static FString FormatClientStatsLine(int32 NodeID, const FVersePredictsClientStats& Stats);
	static FString FormatServerStatsLine(int32 NodeID, const FVersePredictsServerStats& Stats);
#if WITH_ENGINE
	/** One server VERSEPREDICTSSTREAMS line: the node id of a connection, the stream group and each value of Info as Name=number, separated by '|'. */
	static FString FormatStreamsLine(int32 NodeID, const IVersePredictsStreamTransport::FStreamGroupSendInfo& Info);
#endif
	/** Logs the stats line of each client node whose session is still running, cut-off ones included, and of the server node, then the streams line of each stream group of each server connection, without changing any counter. A later session can reuse an ended one's node ID, so the ended session's line would read as the new one's. */
	static void DumpStats();
#endif
};
