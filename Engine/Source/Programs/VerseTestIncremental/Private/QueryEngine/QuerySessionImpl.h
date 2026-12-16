// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryExecutor.h"
#include "QueryEngine/QueryHandleIdentity.h"
#include "QueryEngine/QueryList.h"
#include "QueryEngine/QuerySession.h"

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "HAL/Platform.h"
#include "Templates/UniquePtr.h"

class IQueryFileSystem;

struct FHandleEntry
{
	// Finalized once the handle is bound: to a value, to nothing, or to a forward.
	// Whether it can be read is the state at the end of the forwarding chain, see GetDataItemState.
	EDataItemState State = EDataItemState::Pending;

	// See DemandHandle. What it is forwarded to is then asked for too.
	bool bDemanded = false;

	FIoHash ProducingQuery;
	FIoHash ForwardedTo; // Handle that has the value instead of this one. Zero if not forwarded.
	FIoHash ContentHash; // zero until finalized

	const FDataItemType* Type = nullptr;
	FIoHash SchemaHash; // Of Type when the content was saved. Zero if Type is null.
	void* Object = nullptr; // Live object, a cache: loaded from the content when first read. Null if Type is packed, as the content is read in place.

	// The first of the queries that have a result in which they opened the handle, see FOpenerLink
	FOpenerLink* FirstOpener = nullptr;

	// Queued and checked queries that go no further until the handle is bound. Only a pending handle that is not forwarded has any.
	TQueryList<FExecutionRecord> Waiting;
};

class FQuerySession final : public IQuerySession
{
public:
	explicit FQuerySession(IQueryFileSystem& InFileSystem);
	virtual ~FQuerySession() override;

	FQuerySession(const FQuerySession&) = delete;
	FQuerySession& operator=(const FQuerySession&) = delete;

	virtual void BeginSession(TConstArrayView<FIoHash> ChangedExternalQueries) override;
	virtual TArray<FExternalQuery> GetExternalQueries() const override;
	virtual void Execute(const TQueryHandleUntyped& Target) override;

	virtual IQueryFileSystem& GetFileSystem() override { return FileSystem; }

	virtual EQueryExecutionState GetQueryExecutionState(const FIoHash& QueryIdentity) override;

	virtual FQueryCounters GetQueryCounters() const override;
	virtual TArray<FNamedQueryCounters> GetQueryCountersByName() const override;
	virtual void CountReusedRequest(const FIoHash& QueryIdentity) override;

	virtual void CreateDataItem(const FIoHash& Identity, const FIoHash& ProducingQuery) override;
	virtual void FinalizeDataItem(const FIoHash& Identity, TArray64<uint8>&& Saved, const FDataItemType* Type) override;
	virtual void FinalizeDataItemBytes(const FIoHash& Identity, TArray64<uint8>&& Bytes) override;
	virtual void FinalizeEmptyDataItem(const FIoHash& Identity) override;

	virtual void ForwardDataItem(const FIoHash& Identity, const FIoHash& Target) override;
	virtual FIoHash GetDataItemForward(const FIoHash& Identity) override;
	virtual void DemandDataItem(const FIoHash& Identity) override;

	virtual EDataItemState GetDataItemState(const FIoHash& Identity) override;
	virtual FIoHash GetDataItemProducingQuery(const FIoHash& Identity) override;
	virtual FDataItemRead ReadDataItem(const FIoHash& Identity, const FDataItemType* ReaderType) override;
	virtual FMemoryView GetDataItemBytes(const FIoHash& Identity) override;
	virtual FIoHash GetDataItemContentHash(const FIoHash& Identity) override;

protected:
	virtual FQueryRegistration& AddQueryRegistration(TUniquePtr<FQueryRegistration>&& Registration) override;
	virtual FQueryRegistration* ReinitializeQueryRegistration(UPTRINT Function, const ANSICHAR* Name) override;
	virtual const FQueryRegistration& FindQueryRegistrationByAddress(UPTRINT Function) override;
	virtual void AddQuery(FQueryRequest&& Query) override;

private:
	// Calls the function of every FQueryRegistrar, then finalizes every registration. Can be called again.
	// True if a query the session had already has another ReuseResult than before.
	bool RegisterQueries();

	// True if a type in SchemaHashes has another schema hash than the one there, which is then replaced
	bool UpdateSchemaHashes();

	// Null if no query with the base identity is registered
	const FQueryRegistration* FindRegistration(const FIoHash& BaseIdentity) const;

	// Demands the query that produces the handle, and the same for each handle it forwards to.
	// Each is marked as demanded, so that a forward it gets later is followed when it is made.
	void DemandHandle(const FIoHash& HandleIdentity);

	// A query that was only requested, or is stale, is queued to run. A suspect one is queued to be checked.
	void DemandQuery(const FIoHash& QueryIdentity);

	// Queues the query to run, and demands its input handles.
	void QueueToRun(FExecutionRecord& Record);

	// Moves each of RecordsToAdvance as far as it can go, until there is none
	void AdvanceRecords();

	// Starts the queued query if each of its inputs is finalized. If not, it waits on the first that is not.
	void AdvanceQueuedQuery(FExecutionRecord& Record);

	// Requests each handle the old run of the suspect query opened, in order. The query waits on one that is not
	// finalized yet. If every one has the content hash the old run saw, the query's handles are bound to the content
	// hashes of the old result and it is completed without running. At the first that differs the query is queued to run.
	void AdvanceSuspectCheck(FExecutionRecord& Record);

	// The handle was finalized or forwarded. What waits on it goes on, unless it was forwarded to a handle that is
	// pending, which they then wait on.
	void OnHandleBound(const FIoHash& Identity);

	void DestroyLiveObjects();

	void CreateHandle(const FIoHash& Identity, const FIoHash& ProducingQuery);
	FHandleEntry& GetHandleEntry(const FIoHash& Identity);

	// Asserts that the handle is pending
	FHandleEntry& GetPendingHandleEntry(const FIoHash& Identity);

	// Pending to orphaned, for each of OldHandles that is not in NewHandles, and its metadata.
	// Asserts that no queued or checked query waits on one: what led it there should have run again first.
	void OrphanHandles(const TArray<FIoHash>& OldHandles, const TArray<FIoHash>& NewHandles);

	// The entry at the end of the forwarding chain. Asserts that none on the way is orphaned.
	// bOutForwarded: the handle is not that entry
	FHandleEntry& GetForwardedHandleEntry(const FIoHash& Identity, bool* bOutForwarded = nullptr);

	// The value of a finalized entry that has one, loaded if it is not live. That of a packed type is its content.
	// Identity is for the messages.
	void* GetLiveObject(FHandleEntry& Handle, const FIoHash& Identity, const FDataItemType* ReaderType);

	// As GetForwardedHandleEntry, and asserts that it is finalized
	FHandleEntry& GetFinalizedHandleEntry(const FIoHash& Identity);

	// With CVarPedanticContentHash, logs an error unless the content of the typed entry saves again to the same bytes
	void CheckContentResaves(const FHandleEntry& Handle, const FIoHash& Identity);

	// Pending to finalized. Bytes go to Contents unless their hash is already there.
	void FinalizeWithContent(FHandleEntry& Handle, TArray64<uint8>&& Bytes);

	IQueryFileSystem& FileSystem;

	// By base identity: each query that was requested
	TMap<FIoHash, FQueryCounters> QueryCounters;

	// By base identity: every registered query
	TMap<FIoHash, TUniquePtr<FQueryRegistration>> Registrations;

	// By the address of the query function
	TMap<UPTRINT, FQueryRegistration*> RegistrationsByAddress;

	// True while the functions of the registrars run
	bool bRegistering = false;

	TMap<FIoHash, TUniquePtr<FExecutionRecord>> ExecutionRecords;

	// Each query that completed a run while it was registered as external, in the order they first did
	TArray<FExecutionRecord*> ExternalRecords;
	TMap<FIoHash, FHandleEntry> Handles;
	TMap<FIoHash, TArray64<uint8>> Contents;

	// By Ness type name: each type a query opened a handle as
	TMap<FString, const FDataItemType*> SchemaTypes;

	// Each type a query opened a handle as or finalized one with, and its schema hash at the time
	TMap<const FDataItemType*, FIoHash> SchemaHashes;

	FQueryExecutor Executor;

	// Queued and checked queries to look at: new ones, and those that waited on a handle that is now finalized
	TQueryList<FExecutionRecord> RecordsToAdvance;

	// Number of queries that are queued, and that are checked
	int32 NumQueued = 0;
	int32 NumChecking = 0;
};
