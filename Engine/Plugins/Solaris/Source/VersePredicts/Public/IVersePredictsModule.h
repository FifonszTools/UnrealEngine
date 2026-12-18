// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Modules/ModuleInterface.h"
#include "Templates/UniquePtr.h"
#include "VerseValue.h"
#include "VerseVM/VVMNativeFunction.h"

#include "VersePredictsTypes.h"
#include "UObject/ObjectKey.h"

#define UE_API VERSEPREDICTS_API

class UNetConnection;
enum class EClientCircuitBreakerTripReason : uint8;

/// the <predicts> runtime
UE_API class IVersePredictsModule& VersePredicts();

class IVersePredictsModule : public IModuleInterface
{
public:
	static UE_API FServerOnPredictsClientRuntimeErrorReport ServerOnPredictsClientRuntimeErrorReport;
	static UE_API FClientOnPredictsFieldsReceived ClientOnFieldsReceived;
	static UE_API FClientOnPredictsPayloadReceived ClientOnPayloadReceived;

	UE_API FVersePredictsTimer ClientStartConfirmationTimer(TWeakObjectPtr<UObject> Scope, TFunction<void()> Func);
	UE_API void ClientCancelTimer(FVersePredictsTimer& Timer);

	/// `Context` is the event object the function is subscribed through, or null. The returned ID names the
	/// subscription until `ServerUnregisterPredictsFunc`. The function cell clients receive for the
	/// subscription gets another ID each time the server re-creates it.
	/// The registering site brackets the server's own dispatch of the function in verse::FScopedServerPredictsContext
	/// (execution_listenable::Subscribe, FVerseEventCallbackList::Signal),
	/// so a transform written inside travels with the frame's payload (transform_component).
	template <typename... ArgTypes>
	FVersePredictsID ServerRegisterPredictsFunc(const UWorld* World, UObject* Context, TVerseFunction<void(ArgTypes...)> Func)
	{
		return ServerRegisterPredictsFuncInternal(World, Context, ::MoveTemp(Func));
	}

	UE_API void ServerUnregisterPredictsFunc(FVersePredictsID FuncID);

	UE_API void ClientForEachPredictsFuncInContext(
		FVersePredictsNode Node, FVersePredictsID Context, TFunctionRef<void(UObject* SelfObject)> LoopBody);

	/// Client: calls the `<predicts>` functions delivered for `ContextObject` with `Argument`, in one client execution scope.
	/// Returns false when `ContextObject` is not a client's context, with nothing called.
	UE_API bool ClientInvokePredictsFuncsInContext(const UObject* ContextObject, const FVerseValue& Argument);
	/// The same, calling only the functions whose Self `ShouldInvoke` lets through.
	UE_API bool ClientInvokePredictsFuncsInContext(
		const UObject* ContextObject, double Argument, TFunctionRef<bool(UObject* SelfObject)> ShouldInvoke);

	UE_API int32 ClientNumPredictsFuncsInContext(FVersePredictsNode Node, FVersePredictsID Context);

	/// Fires after a new `<predicts>` function cell is installed on this client with `Context ==
	/// ContextObject`. `ContextObject` must be registered on a client - call after (or from within)
	/// the managed handler's `ClientSetObjectID` thunk.
	UE_API FDelegateHandle ClientAddPredictsFuncRegistrationListener(
		UObject* ContextObject, FClientOnPredictsFuncRegistered Delegate);

	UE_API void ClientRemovePredictsFuncRegistrationListener(UObject* ContextObject, FDelegateHandle Handle);

	UE_API bool IsObjectRegistered(const UObject* Obj);

	// server: always `false`
	// client: `true` if Obj is known to this client's <predicts> runtime
	UE_API bool IsClientObject(const UObject* Obj);

	/** True if Obj is registered on a client and currently usable by Predicts. Game thread only. */
	UE_API bool IsBoundClientObjectUsable(const UObject* Obj);

	// Returns an ID whose IsValid() is false if Obj is not registered with <predicts>.
	UE_API FVersePredictsID ObjectIdOf(const UObject* Obj, FVersePredictsNode* OutNode = nullptr);

	UE_API void ServerAddEventTriggers(const UWorld* World, UObject* Root, std::initializer_list<UObject*> Events);

	// "managed object" support: for interop with frameworks that implement their own replication
	UE_API void WithManagedObjectHandler(
		const FString& Context, TFunction<void(FVersePredictsManagedObjectHandler&)> F);

	UE_API bool IsRunningInNonVkEditClientPredictsContext();
	UE_API bool IsRunningInClientPredictsContext();
	/**
	 * Server: inside the run of a <predicts> handler (verse::FScopedServerPredictsContext),
	 * where a write to replicated state is the server's side of a prediction.
	 */
	UE_API bool IsRunningInServerPredictsContext();

	// returns `true` whenever `Obj` can't be used in a <predicts> context (eg. if the object
	// !IsValid, or if it's a managed object and its owning handler deems it unusable).
	UE_API bool ClientShouldAbortOnAccessOf(const UObject* Obj);
	UE_API void ClientAbortCurrentPredictsContext();

	UE_API void ClientResetCircuitBreaker();

	/// Returns the counters of every client node in this process summed (one on a game client) and zeroes them, so a caller reporting once per session sees that session only.
	UE_API FVersePredictsClientStats ConsumeLocalClientStats();
#if WITH_ENGINE
	/** Returns the server's <predicts> close reason for Player, or nullptr if none was recorded. */
	UE_API const TCHAR* ServerGetConnectionCloseReason(const class APlayerController& Player) const;
#endif
	/// Returns the counters of every client node in this process summed, cut-off nodes included, and leaves them as they are.
	UE_API FVersePredictsClientStats PeekLocalClientStats() const;
	/// Server: the counters the next "VersePredicts.ServerStats" net analytics event would send, left as they are; zeros when this process has no server state.
	UE_API FVersePredictsServerStats PeekServerStats() const;

	/// UE hookups
	UE_API void ServerOnPlayerJoined(APlayerController*);
	/**
	 * Server: whether a whole payload, empty or not, went to Player within the last Seconds on its net driver's clock.
	 * On the data streams the lead of Player's connection answers for its players.
	 * False for a player the <predicts> runtime doesn't replicate to.
	 */
	UE_API bool ServerSentPayloadWithin(const APlayerController& Player, double Seconds) const;
	UE_API void SetIsVkEditHook(TFunction<bool(UWorld*)>&&);
	const TFunction<bool(UWorld*)>& GetIsVkEditHook() const { return _IsVkEditHook; }
	/** Shows Message on the screen of the client whose world is World, on the device it runs on. Called on the game thread, outside any <predicts> call. */
	UE_API void SetShowClientScreenMessageHook(TFunction<void(UWorld*, const FString&)>&&);
	const TFunction<void(UWorld*, const FString&)>& GetShowClientScreenMessageHook() const { return _ShowClientScreenMessageHook; }

	/// IModuleInterface
	static UE_API IVersePredictsModule& Get();
	UE_API virtual void StartupModule() override;
	UE_API virtual void ShutdownModule() override;

	/// test interface
#if !WITH_ENGINE
	// The two questions the server asks Iris: is Source in the client's scope, and which handle does Source
	// replicate under now (0 for none).
	TFunction<bool(UObject*, FVersePredictsNode)> DebugIsObjectRelevantForClient;
	TFunction<uint64(UObject*)> DebugGetIrisHandle;
	int32 DebugNumRelevancyFollowers(UObject* Source);
	int32 DebugNumRelevancySources();
	bool DebugClientIsObjectRelevant(const UObject* Object);
	// An Iris scope change for one client whose object still resolves, replicating under IrisHandle.
	void DebugNotifyIrisScopeChanged(UObject* Source, uint64 IrisHandle, FVersePredictsNode ClientNode, bool bInScope);
	// An Iris scope-out whose object no longer resolves; it carries the handle alone.
	void DebugNotifyIrisScopeOutUnresolved(uint64 IrisHandle);
	// The function cell that currently stands for the subscription ServerRegisterPredictsFunc returned
	// SubscriptionID for; invalid while it has none.
	FVersePredictsID DebugServerFuncCellID(FVersePredictsID SubscriptionID);
	void DebugClientReceiveInvalidPacket();
#endif
	void DebugSetObjectRelevancy(UObject* Obj, FVersePredictsNode ClientNode, bool bRelevant);
	void DebugNetModeOverrideServer();
	void DebugNetModeOverrideClient(int32 NodeID);
	void DebugReplicateToClients();
	UObject* DebugFindObjectWithID(FVersePredictsID);
	UE_API UClass* DebugClientTryLoadClass(const FString& ClassPath, int32* OutPendingLoadCount = nullptr);
	UE_API void DebugClientCompleteClassPackageLoad(const FString& ClassPath);
	UE_API UClass* DebugClientTryLoadClassInWorld(const UWorld* ClientWorld, const FString& ClassPath);
	UE_API void DebugCallAfterDelay(FVersePredictsNode NodeID, float Delay, TFunction<void()> Func);
	UE_API bool DebugCallPendingTickFunctions();
	void DebugClientMarkConnectionStale();
	void DebugClientAssertNoStagedFields(FVersePredictsNode ClientNode, bool bExpectPendingPayload);
	bool DebugClientTryInvokeFunc(FVersePredictsID FuncID);
	bool DebugServerIsKnownClient(int32 NodeID);
	void DebugRemoveClientWithID(int32 NodeID);
	UE_API bool DebugServerIsObjectFieldDirty(UObject* Obj, const FAnsiString& FieldName);
	/** IsRunnable, for specs outside this module. */
	UE_API bool DebugIsRunnable(const UObject* WorldContext = nullptr) const;
	/** Server: whether Obj is a native field root of the reachability walk, for tests outside this module. */
	UE_API bool DebugIsNativeFieldRoot(const UObject* Obj) const;
	/** Server: whether Obj is an extra root of the reachability walk, for tests outside this module. */
	UE_API bool DebugIsExtraRoot(const UObject* Obj) const;
#if WITH_ENGINE && WITH_EDITOR && WITH_AUTOMATION_WORKER
	/** Test-only: a client's loads of ClassPath stay pending, as an async load that hasn't finished, until released, even when the class is loaded. */
	UE_API void DebugStallClientClassLoads(const FString& ClassPath);
	/** Test-only: the client class loads a stall holds. */
	UE_API int32 DebugNumStalledClientClassLoads() const;
	/** Test-only: ends every stall and completes the class loads it held. */
	UE_API void DebugReleaseStalledClientClassLoads();
	/** Test-only: the server's cut-off count as ClientWorld's <predicts> connection last received it, odd while cut off; -1 while it has none. */
	UE_API int64 DebugGetClientServerCutOffCount(const UWorld* ClientWorld) const;
	/** Test-only: sends, from ClientWorld's <predicts> connection, the trip report its own <predicts> calls send, with a raw reason; false while it has none. */
	UE_API bool DebugClientReportCircuitBreakerTrip(const UWorld* ClientWorld, uint8 Reason = 0);
	/** Test-only: sends, from ClientWorld's <predicts> connection, the reset request a client that reported its trip sends at a new round; false while it has none. */
	UE_API bool DebugClientRequestCircuitBreakerReset(const UWorld* ClientWorld);
	/** Test-only: ClientWorld's nodes the server cut off, which have no client state until a re-arm. */
	UE_API int32 DebugNumCutOffClients(const UWorld* ClientWorld) const;
	/** Test-only: hands ClientWorld's <predicts> connection a packet as the server's RPC transport would; false while it has none. */
	UE_API bool DebugClientReceiveServerPacket(const UWorld* ClientWorld, const TArray<uint8>& Packet);
	/** Test-only: whether ClientWorld's <predicts> client still has a pending missing ObjectHeader for ServerObjectCellID. */
	UE_API bool DebugClientHasPendingMissingHeaderForObject(const UWorld* ClientWorld, FVersePredictsID ServerObjectCellID) const;
#endif

	/// reset (unlink from UE, etc.)
	UE_API void ResetAllDataAndCallbacks();

	/**
	 * Blocks or unblocks <predicts> in World: while blocked, IsRunnable is false for any context whose world is World, so no player connection or
	 * object registration in World is given <predicts>. A block lasts until it is lifted or World is cleaned up. A null World is ignored.
	 */
	UE_API void SetBlockedForWorld(const UWorld* World, bool bBlocked);

	/** True while SetBlockedForWorld blocks World; false for a null World. */
	UE_API bool IsBlockedForWorld(const UWorld* World) const;

	UE_API void ServerMarkObjectFieldDirty(const UWorld* World, UObject* Obj, const verse::string& FieldName);
	UE_API void ServerMarkObjectFieldDirty(const UWorld* World, UObject* Obj, const FAnsiString& FieldName);
	/**
	 * Server: registers Obj and keeps it as an extra root of the reachability walk while Obj is alive,
	 * so its <predicts> vars reach every relevant client (including late joiners and range re-entry)
	 * even when no <predicts> handler or var references it.
	 */
	UE_API void ServerAddExtraRoot(const UWorld* World, UObject* Obj);

	/**
	 * Server: whether any extra roots are currently registered (cheap early-out before walking teardown components).
	 */
	UE_API bool ServerHasExtraRoots() const;

	/**
	 * Server: stops keeping Obj as an extra root of the reachability walk.
	 * Does not tear down existing cells; if Obj is still reachable through a subscription or <predicts> var,
	 * it continues replicating. Safe to call when Obj is not rooted or when no server state exists.
	 */
	UE_API void ServerRemoveExtraRoot(UObject* Obj);

	/**
	 * Server: adds Obj as an extra root only when Obj is a non-template instance of a non-native
	 * UVerseClass that declares or inherits at least one non-extern <predicts> var or field from
	 * a non-native class or interface. Native classes are ignored so their C++ code retains sole
	 * control over ServerAddExtraRoot.
	 */
	UE_API void ServerAddExtraRootIfUserPredicts(const UWorld* World, UObject* Obj);

	/**
	 * Server: removes Obj from ExtraRoots only when Obj qualifies under the same non-native
	 * user-<predicts> predicate as ServerAddExtraRootIfUserPredicts. Safe to call when Obj is not
	 * rooted or when no server state exists; never disturbs native extra roots.
	 */
	UE_API void ServerRemoveExtraRootIfUserPredicts(UObject* Obj);

	/** Forgets a field ServerMarkObjectFieldDirty marked before the pass sent it, for every client. */
	UE_API void ServerClearObjectFieldDirty(const UWorld* World, UObject* Obj, const FAnsiString& FieldName);

	enum class ENativeFieldReplication : uint8
	{
		WhenMarked,
		IncludeInFullState,
	};

	/**
	 * A UPROPERTY of a native Verse class that native code may send with the <predicts> payload under FieldName,
	 * although it is no <predicts> var:
	 * registered on the server and on every client at module startup,
	 * marked on the server with ServerMarkObjectFieldDirty,
	 * and delivered to ClientOnFieldsReceived like a var, for a listener to claim.
	 * An object marked this way is a root of the reachability walk for the clients it is relevant to,
	 * for as long as a client is still owed the field. IncludeInFullState also sends the current value on first sight and full resynchronization.
	 */
	UE_API void RegisterNativeReplicatedField(UClass* Class, const FAnsiString& FieldName, FName PropertyName, ENativeFieldReplication Replication = ENativeFieldReplication::WhenMarked);

	/** The property RegisterNativeReplicatedField registered under FieldName for Class or one of its super classes, or null. */
	UE_API FProperty* FindNativeReplicatedField(const UClass* Class, const FAnsiString& FieldName) const;

	/**
	 * Client: whether a newer server state of Obj is known to be on its way over the <predicts> data streams: a lost record the server sends again
	 * or replaces with a full record, a record whose values travel on the definitions stream, or a record whose other parts haven't arrived.
	 * A state cache waits for it rather than take the wait for a change the server never made. False over the RPC.
	 */
	UE_API bool ClientIsStateInFlight(const UObject& Obj) const;

	struct FServerState;
	struct FClientState;
	friend struct FNodeState;
	friend struct FServerState;
	friend struct FClientState;
	friend struct PredictsHooks;

	UE_API FVersePredictsID ServerRegisterObject(const UWorld* World, UObject* Obj);

	/**
	 * Server: ends what clients were told Obj is, for an object whose identity for networking changed: an entity added under another parent
	 * loses its stable name and replicates under a new handle. Its cells are torn down, on every client too, and a subscription or a var
	 * that still leads to Obj registers it again, with an identity read then. Does nothing for an object the server has not registered,
	 * nor for one it names through another object's handle: the cells of that one end with the handle.
	 */
	UE_API void ServerUnregisterObject(UObject* Obj);

 private:
	friend struct VersePredictsCompilerIntrinsics;
	friend class FVerseVMEngineEnvironment;
#if !WITH_ENGINE || (WITH_EDITOR && WITH_AUTOMATION_WORKER)
	friend class FScopedPredictsDebugFrame;
#endif

	bool IsRunnable(const UObject* WorldContext) const;
	template <typename ArgumentType, typename ShouldInvokeType>
	bool ClientInvokePredictsFuncs(const UObject* ContextObject, const ArgumentType& Argument, ShouldInvokeType&& ShouldInvoke);

	UE_API FVersePredictsID ServerRegisterPredictsFuncInternal(const UWorld* World, UObject* Context, FVerseFunction F);

	void OnClientConnectionReady(FVersePredictsNode Node, class AVersePredictsClientConnection*);
#if WITH_ENGINE && WITH_EDITOR && WITH_AUTOMATION_WORKER
	/** The <predicts> connection of ClientWorld's first client state that has one, or else of its first cut-off node. */
	class AVersePredictsClientConnection* DebugFindClientConnection(const UWorld* ClientWorld) const;
#endif

	FVersePredictsTimer ClientSetTimer(FVersePredictsNode Node, float SecondsBeforeFire, TFunction<void()> Func);

	template <typename T>
	struct TOnePerNode
	{
		T& Get(int32 NodeID) { return Nodes.FindOrAdd(NodeID, T{}); }
		T* Find(int32 NodeID) { return Nodes.Find(NodeID); }
		TMap<int32, T> Nodes;
	};

	FServerState* Server();
	FClientState* GetOrCreateClient(FVersePredictsNode NodeID);
	FClientState* FindClient(FVersePredictsNode NodeID);
	void ResetClientExecutionBudgets();
	struct FNodeState& NodeState(FVersePredictsNode NodeID);
	struct FNodeState* FindNodeState(FVersePredictsNode NodeID);

	FServerState* _Server{nullptr};
	/** Server: _Server's counters with the loaded declaration counts filled in; zeros when this process has no server state. */
	FVersePredictsServerStats ReadServerStats() const;
	TOnePerNode<FClientState*> _Clients;
	using FFuncRegListenerDelegate = TMulticastDelegate<void(const FPredictsFuncRegistration&)>;
	/** Client: per node and context cell, the function registration listeners. They outlive the node's client state, which a cut-off ends. */
	TMap<int32, TMap<FVersePredictsID, FFuncRegListenerDelegate>> _FuncRegListeners;
	/** Client: a node the server cut off has no client state. Its connection says it is tripped, and the counters it had wait for its next state. */
	struct FCutOffClient
	{
		TWeakObjectPtr<class AVersePredictsClientConnection> Connection;
		FVersePredictsClientStats Stats;
	};
	TMap<int32, FCutOffClient> _CutOffClients;
	/** Client: one frame's <predicts> values, summed over the process's client states, for the per-frame CSV stats and trace counters. */
	struct FClientFrameStats
	{
		double ExecutionMs = 0.0;
		uint64 BytesReceived = 0;
		uint64 Invokes = 0;
		int32 OverBudgetClients = 0;
		uint64 Trips = 0;
		double BreakerLevel = 0.0;
		bool bHasEndedClients = false;
	};
	/** Client: the values of client states a server cut-off ended during the frame, kept until the frame's stats are recorded. */
	FClientFrameStats _EndedClientFrameStats;
	/** The client state of a node the server cut off ends once the call that learned of the cut-off has unwound. */
	void ClientEndCutOffState(FVersePredictsNode Node);
#if WITH_ENGINE
	/** Tracks which local players have seen the last server cut-off on a network connection. */
	struct FCountedServerCutOff
	{
		EClientCircuitBreakerTripReason Reason{};
		TArray<FObjectKey, TInlineAllocator<4>> PlayerConnections;
	};
	TMap<TWeakObjectPtr<UNetConnection>, FCountedServerCutOff, FDefaultSetAllocator, TWeakObjectPtrMapKeyFuncs<TWeakObjectPtr<UNetConnection>, FCountedServerCutOff>> _CountedServerCutOffs;
	/** The server records the same close reason for all players sharing a connection. */
	TMap<TWeakObjectPtr<const class APlayerController>, EPredictsConnectionCloseReason, FDefaultSetAllocator,
		 TWeakObjectPtrMapKeyFuncs<TWeakObjectPtr<const class APlayerController>, EPredictsConnectionCloseReason>> _ServerClosedConnectionPlayers;
	/** Claims the server cut-off for this local player. Returns false if another player already counted it. */
	bool ClientClaimServerCutOff(const class AVersePredictsClientConnection* PlayerConnection, EClientCircuitBreakerTripReason Reason);
	/** The connection of World's first cut-off node. */
	class AVersePredictsClientConnection* FindCutOffClientConnection(const UWorld* World) const;
#endif
	const FVersePredictsManagedObjectHandler* FindManagedObjectHandler(uint32 ManagedContext) const;
	TMap<uint32, TUniquePtr<FVersePredictsManagedObjectHandler>> _ManagedObjectHandlers;
	struct FNativeReplicatedField
	{
		FName PropertyName;
		ENativeFieldReplication Replication;
	};
	TMap<TObjectKey<UClass>, TMap<FAnsiString, FNativeReplicatedField>> _NativeReplicatedFields;
	TMap<TWeakObjectPtr<UObject>,
		 FVersePredictsNode,
		 FDefaultSetAllocator,
		 TWeakObjectPtrMapKeyFuncs<TWeakObjectPtr<UObject>, FVersePredictsNode>> _NodeFromObject;
	FDelegateHandle _ClientExecutionOnBeginFrameCallbackHandle;
	FDelegateHandle _PostGCDelegateHandle;
	FDelegateHandle _PreGCDelegateHandle;
	FDelegateHandle _ContentPathMountedHandle;
	FDelegateHandle _ContentPathDismountedHandle;
	// Mount points are process-wide, so every client node releases against the same set
	TSet<FName> _DismountedMountPoints;
	TFunction<bool(UWorld*)> _IsVkEditHook;
	TFunction<void(UWorld*, const FString&)> _ShowClientScreenMessageHook;
	/** Worlds where <predicts> is not runnable (SetBlockedForWorld). A world leaves the set as it is cleaned up. */
	TSet<TWeakObjectPtr<const UWorld>> _BlockedWorlds;
	FDelegateHandle _WorldCleanupHandle;
	/** Server: each world's tick samples the health of its connections' <predicts> streams, whether or not a replication pass runs. */
	FDelegateHandle _WorldPostActorTickHandle;
};

#undef UE_API
