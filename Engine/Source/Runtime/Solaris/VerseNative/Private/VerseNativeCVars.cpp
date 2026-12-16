// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "VerseNativeCVars.h"

namespace Verse
{
bool GLogEpicAuthoredVerseAPICalls = true;
FAutoConsoleVariableRef CVarLogEpicAuthoredVerseAPICalls(
	TEXT("Verse.LogEpicAPICalls"),
	GLogEpicAuthoredVerseAPICalls,
	TEXT("If true, log Epic API Verse functions that are called during runtime, send the report to analytics"));

TAutoConsoleVariable<bool> CVarCheckWorldContextForVerseTasks(TEXT("Verse.CheckWorldContextForVerseTasks"), true, TEXT("If true, Verse tasks will suspend unless a valid outer object for the task's content scope exists. This prevents leaking Verse tasks from executing any further Verse code after the server has begun shutting down."));

TAutoConsoleVariable<bool> CVarCheckAutoRTFMForTaskGroups(TEXT("Verse.CheckAutoRTFMForTaskGroups"), true, TEXT("If true, Verse task groups will enable additional validation for AutoRTFM transactions."));

TAutoConsoleVariable<int> CVarPredictsEnabled(
    TEXT("Verse.Predicts.Enabled"),
	0,
	TEXT("Enable <predicts> runtime functionality."));

TAutoConsoleVariable<float> CVarPredictsClientLoadRetryDelaySeconds(
	TEXT("Verse.Predicts.ClientLoadRetryDelaySeconds"),
	1.0f,
	TEXT("Seconds to wait before retrying a client replication payload with unavailable data. 0 retries on the next tick."));

TAutoConsoleVariable<float> CVarPredictsClientPerTickBudgetSeconds(
	TEXT("Verse.Predicts.ClientPerTickBudgetSeconds"),
	0.010f,
	TEXT("Reference per-tick <predicts> execution time target in seconds reported through FClientCircuitBreakerState (for opt-in Cadence budgeting and diagnostics); exceeding it does not abort calls or charge the circuit breaker."));

float GPredictsClientHangThresholdSeconds = 1.0f;
FAutoConsoleVariableRef CVarPredictsClientHangThresholdSeconds(
	TEXT("Verse.Predicts.ClientHangThresholdSeconds"),
	GPredictsClientHangThresholdSeconds,
	TEXT("Wall-clock time in seconds one top-level client <predicts> call or coroutine resume may run before it is aborted as a hang and charged to the circuit breaker."));

int32 GPredictsClientCallMaxLoopIterations = 1000000;
FAutoConsoleVariableRef CVarPredictsClientCallMaxLoopIterations(
	TEXT("Verse.Predicts.ClientCallMaxLoopIterations"),
	GPredictsClientCallMaxLoopIterations,
	TEXT("Script loop-iteration budget for each top-level client <predicts> execution, shared by nested calls."));

#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
int32 GPredictsClientCallMaxRecursionDepth = 120;
FAutoConsoleVariableRef CVarPredictsClientCallMaxRecursionDepth(
	TEXT("Verse.Predicts.ClientCallMaxRecursionDepth"),
	GPredictsClientCallMaxRecursionDepth,
	TEXT("Deepest nesting of Verse function calls allowed while a client <predicts> execution runs."));
#endif

TAutoConsoleVariable<float> CVarPredictsCircuitBreakerCapacity(
	TEXT("Verse.Predicts.CircuitBreakerCapacity"),
	10.0f,
	TEXT("Abort bucket level that trips the per-client <predicts> circuit breaker."));

TAutoConsoleVariable<float> CVarPredictsCircuitBreakerLeakRate(
	TEXT("Verse.Predicts.CircuitBreakerLeakRate"),
	0.1f,
	TEXT("Abort bucket level drained per second for the per-client <predicts> circuit breaker."));

TAutoConsoleVariable<int32> CVarPredictsClientErrorReportMaxUncompressedSize(
	TEXT("Verse.Predicts.ClientErrorReportMaxUncompressedSize"),
	256 * 1024,
	TEXT("Maximum uncompressed size (bytes) accepted for one client <predicts> runtime-error report."));

TAutoConsoleVariable<int32> CVarPredictsClientErrorReportMaxTextSize(
	TEXT("Verse.Predicts.ClientErrorReportMaxTextSize"),
	64 * 1024,
	TEXT("Maximum total text size (bytes) accepted for one client <predicts> runtime-error report. The message and the rendered callstack share this single budget."));

bool GPredictsTransportUseDataStreams = true;
FAutoConsoleVariableRef CVarPredictsTransportUseDataStreams(
	TEXT("Verse.Predicts.Transport.UseDataStreams"),
	GPredictsTransportUseDataStreams,
	TEXT("Server: replicate <predicts> state to clients that connect from now on over the VersePredicts Iris data streams instead of the reliable RPC. ")
	TEXT("A client takes whatever transport its server chose, so only the server's value matters."));

bool GPredictsSendEmptyPayloads = true;
FAutoConsoleVariableRef CVarPredictsSendEmptyPayloads(
	TEXT("Verse.Predicts.SendEmptyPayloads"),
	GPredictsSendEmptyPayloads,
	TEXT("Server: a replication pass sends an empty payload to a client that had no payload for Verse.Predicts.EmptyPayloadAfterSeconds, so the server frame a payload carries tells the client how far the server got. ")
	TEXT("0 sends a payload only when it has data, as before. ")
	TEXT("A client reports the server frame of every payload it takes in whatever its own value, so only the server's value matters."));

float GPredictsEmptyPayloadAfterSeconds = 0.0f;
FAutoConsoleVariableRef CVarPredictsEmptyPayloadAfterSeconds(
	TEXT("Verse.Predicts.EmptyPayloadAfterSeconds"),
	GPredictsEmptyPayloadAfterSeconds,
	TEXT("Server, with Verse.Predicts.SendEmptyPayloads: how long a client goes without a payload of any kind before a replication pass sends it an empty one. ")
	TEXT("0 sends one on every pass that has nothing for the client."));

int32 GPredictsDefinitionsMaxEnqueuedBytes = 16 * 1024 * 1024;
FAutoConsoleVariableRef CVarPredictsDefinitionsMaxEnqueuedBytes(
	TEXT("Verse.Predicts.Definitions.MaxEnqueuedBytes"),
	GPredictsDefinitionsMaxEnqueuedBytes,
	TEXT("Unacknowledged <predicts> definition bytes a client's data stream may hold on the server before the connection is closed, and received bytes the client may hold before dispatching them. Read when the stream opens."));

int32 GPredictsFieldLaneMaxInlineValueBytes = 4096;
FAutoConsoleVariableRef CVarPredictsFieldLaneMaxInlineValueBytes(
	TEXT("Verse.Predicts.FieldLane.MaxInlineValueBytes"),
	GPredictsFieldLaneMaxInlineValueBytes,
	TEXT("Server: a <predicts> field value encoded larger than this is sent reliably on the definitions stream, outside the object's frames, instead of on the field stream. ")
	TEXT("Smaller values go on the field stream, split across packets when they don't fit one."));

bool GPredictsFieldLaneCompress = true;
FAutoConsoleVariableRef CVarPredictsFieldLaneCompress(
	TEXT("Verse.Predicts.FieldLane.Compress"),
	GPredictsFieldLaneCompress,
	TEXT("Server: LZ4-compress <predicts> field packets and the field records sent on the definitions stream. A compressed packet carries more records in the same bytes. ")
	TEXT("A client reads either form, so only the server's value matters."));

TAutoConsoleVariable<bool> CVarPredictsFieldLaneColumns(
	TEXT("Verse.Predicts.FieldLane.Columns"),
	true,
	TEXT("Server: 1 (default) tries field columns on LZ4 field packets and sends them only when smaller than rows. 0 leaves LZ4 field packets in rows."));

bool GPredictsFieldLaneCoalesceFrames = false;
FAutoConsoleVariableRef CVarPredictsFieldLaneCoalesceFrames(
	TEXT("Verse.Predicts.FieldLane.CoalesceFrames"),
	GPredictsFieldLaneCoalesceFrames,
	TEXT("Server: 0 (default) queues every replication pass's changes of an object for a data-stream client and sends them in order, one per object per packet, up to Verse.Predicts.FieldLane.MaxQueuedFrames; ")
	TEXT("a lost one is sent again with the values no newer pass changed. ")
	TEXT("1 sends each object's newest state when the field stream falls behind and skips the older ones; a lost one makes the object wait for a full record."));

int32 GPredictsFieldLaneMaxQueuedFrames = 30;
FAutoConsoleVariableRef CVarPredictsFieldLaneMaxQueuedFrames(
	TEXT("Verse.Predicts.FieldLane.MaxQueuedFrames"),
	GPredictsFieldLaneMaxQueuedFrames,
	TEXT("Server, with Verse.Predicts.FieldLane.CoalesceFrames 0: most replication passes' changes queued for one object of one client; past it the two oldest are merged into one."));

int32 GPredictsFieldLaneDebugSkipPassPeriod = 0;
FAutoConsoleVariableRef CVarPredictsFieldLaneDebugSkipPassPeriod(
	TEXT("Verse.Predicts.FieldLane.Debug.SkipPassPeriod"),
	GPredictsFieldLaneDebugSkipPassPeriod,
	TEXT("Server, for tests: out of every this many replication passes, the last Verse.Predicts.FieldLane.Debug.SkipPassCount send no field values to data-stream clients, ")
	TEXT("so their changes reach the client merged into the next pass's, as when the field stream falls behind. 0 skips none."),
	ECVF_Cheat);

int32 GPredictsFieldLaneDebugSkipPassCount = 1;
FAutoConsoleVariableRef CVarPredictsFieldLaneDebugSkipPassCount(
	TEXT("Verse.Predicts.FieldLane.Debug.SkipPassCount"),
	GPredictsFieldLaneDebugSkipPassCount,
	TEXT("Server, for tests: how many passes of each Verse.Predicts.FieldLane.Debug.SkipPassPeriod send no field values."),
	ECVF_Cheat);

float GPredictsFieldLaneDebugSkipPassChance = 0.0f;
FAutoConsoleVariableRef CVarPredictsFieldLaneDebugSkipPassChance(
	TEXT("Verse.Predicts.FieldLane.Debug.SkipPassChance"),
	GPredictsFieldLaneDebugSkipPassChance,
	TEXT("Server, for tests: chance, 0 to 1, that a replication pass sends no field values to a data-stream client, drawn from a fixed seed per client."),
	ECVF_Cheat);

TAutoConsoleVariable<int32> CVarPredictsNativeClassCompatibilityEnforcement(
	TEXT("Verse.Predicts.NativeClassCompatibilityEnforcement"),
	static_cast<int32>(EPredictsNativeClassCompatibilityEnforcement::WarnAndIgnoreObject),
	TEXT("How the server responds when <predicts> would replicate an object whose native class, or a native ancestor, lacks @predicts_compatible: ")
	TEXT("0 no check, 1 don't replicate it and warn, 2 also raise a Verse runtime error."));

bool GPredictsCircuitBreakerCutOffServerData = true;
FAutoConsoleVariableRef CVarPredictsCircuitBreakerCutOffServerData(
	TEXT("Verse.Predicts.CircuitBreaker.CutOffServerData"),
	GPredictsCircuitBreakerCutOffServerData,
	TEXT("Server: a client whose <predicts> circuit breaker trips gets no more <predicts> data until a breaker reset re-arms it, and stops applying what is still on its way. ")
	TEXT("0 keeps replicating to tripped clients."));

bool GPredictsEnableWithSplitScreen = false;
FAutoConsoleVariableRef CVarPredictsEnableWithSplitScreen(
	TEXT("Verse.Predicts.EnableWithSplitScreen"),
	GPredictsEnableWithSplitScreen,
	TEXT("Server: false gives no <predicts> to the players of a client connection that carries splitscreen players, from the moment it does until the connection closes. ")
	TEXT("true lets splitscreen connections run <predicts>."));

float GPredictsCircuitBreakerMinRearmIntervalSeconds = 30.0f;
FAutoConsoleVariableRef CVarPredictsCircuitBreakerMinRearmIntervalSeconds(
	TEXT("Verse.Predicts.CircuitBreaker.MinRearmIntervalSeconds"),
	GPredictsCircuitBreakerMinRearmIntervalSeconds,
	TEXT("Server: fewest seconds between two re-arms of one client after circuit breaker resets, each of which costs a full resync. A reset that comes sooner waits."));

int32 GPredictsNetBreakerMode = 2;
FAutoConsoleVariableRef CVarPredictsNetBreakerMode(
	TEXT("Verse.Predicts.NetBreaker.Mode"),
	GPredictsNetBreakerMode,
	TEXT("Server: whether the <predicts> data streams of a connection that can't carry them trip the connection's circuit breakers. ")
	TEXT("0 doesn't watch connections, 1 logs where it would trip, 2 trips. A vkedit session only logs."));

float GPredictsNetBreakerCapacity = 15.0f;
FAutoConsoleVariableRef CVarPredictsNetBreakerCapacity(
	TEXT("Verse.Predicts.NetBreaker.Capacity"),
	GPredictsNetBreakerCapacity,
	TEXT("Server: seconds of overload in a connection's leaky bucket that trip it. It leaks 0.25 s a second, so about 20 s of continuous overload trips, and a connection overloaded less than a quarter of the time never does."));

float GPredictsNetBreakerRearmHealthySeconds = 10.0f;
FAutoConsoleVariableRef CVarPredictsNetBreakerRearmHealthySeconds(
	TEXT("Verse.Predicts.NetBreaker.RearmHealthySeconds"),
	GPredictsNetBreakerRearmHealthySeconds,
	TEXT("Server: seconds a connection cut off for overload must look healthy, each unhealthy second taking two back, before a circuit breaker reset re-arms it; ")
	TEXT("a reset before then waits for it. A second overload trip on the connection is final."));

int32 GPredictsNetBreakerDebugAssumeOverloadedLink = 0;
FAutoConsoleVariableRef CVarPredictsNetBreakerDebugAssumeOverloadedLink(
	TEXT("Verse.Predicts.NetBreaker.Debug.AssumeOverloadedLink"),
	GPredictsNetBreakerDebugAssumeOverloadedLink,
	TEXT("Server, for tests: 1 samples a connection every tick from the end of its initial sync, without a grace period, with its send rate taken as at its floor and its route as congested, ")
	TEXT("so only <predicts> falling behind decides. 2 also counts any field lag as falling behind. With Verse.Predicts.NetBreaker.Capacity 0 the first such sample trips."),
	ECVF_Cheat);

}
