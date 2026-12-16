// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QuerySessionImpl.h"

#include "QueryEngine/QueryContextImpl.h"
#include "QueryEngine/QueryInvalidation.h"
#include "QueryEngine/QueryTrace.h"

#include "HAL/IConsoleManager.h"
#include "HAL/UnrealMemory.h"
#include "Logging/LogMacros.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CString.h"
#include "Templates/UnrealTemplate.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseQuerySession, Display, All);

static TAutoConsoleVariable<bool> CVarPedanticContentHash(
	TEXT("VerseIncremental.PedanticContentHash"),
	true,
	TEXT("When a typed data item is finalized, load its saved blob into a scratch value, save that again, and report an error if the hash differs from the content hash."));

static uint64 GetTraceId(const FExecutingQuery& Query)
{
	return static_cast<uint64>(reinterpret_cast<UPTRINT>(&Query));
}

FIoHash IQuerySession::MakeQueryOutputIdentity(const FIoHash& QueryIdentity)
{
	return MakeHandleIdentity(QueryIdentity, 0);
}

FQuerySession::FQuerySession(IQueryFileSystem& InFileSystem)
	: FileSystem(InFileSystem)
{
	check(GCurrentQuerySession == nullptr);
	GCurrentQuerySession = this;
}

void FQuerySession::RegisterQueries()
{
	bRegistering = true;
	for (const FQueryRegistrar* Registrar = FQueryRegistrar::GetFirst(); Registrar != nullptr; Registrar = Registrar->Next)
	{
		Registrar->RegisterQueries(*this);
	}
	bRegistering = false;

	for (const TPair<FIoHash, TUniquePtr<FQueryRegistration>>& Registration : Registrations)
	{
		// Still finalized from the time before: nothing registered it this time
		checkf(!Registration.Value->IsFinalized(), TEXT("Query %hs was registered before and is not any more."), Registration.Value->Name);

		Registration.Value->Finalize();
	}
}

FQueryRegistration* FQuerySession::ReinitializeQueryRegistration(UPTRINT Function, const ANSICHAR* Name)
{
	checkf(bRegistering, TEXT("Query `%hs` was registered outside the function of an FQueryRegistrar."), Name);

	FQueryRegistration* const* Found = RegistrationsByAddress.Find(Function);
	if (Found == nullptr)
	{
		return nullptr;
	}

	FQueryRegistration* Registration = *Found;
	checkf(FCStringAnsi::Strcmp(Registration->Name, Name) == 0, TEXT("Query `%hs` was registered before as `%hs`."), Name, Registration->Name);

	// Not finalized: registered earlier in this same pass
	checkf(Registration->IsFinalized(), TEXT("Query `%hs` was registered twice."), Name);
	Registration->Initialize();
	return Registration;
}

FQueryRegistration& FQuerySession::AddQueryRegistration(TUniquePtr<FQueryRegistration>&& Registration)
{
	checkf(bRegistering, TEXT("Query `%hs` was registered outside the function of an FQueryRegistrar."), Registration->Name);
	checkf(!RegistrationsByAddress.Contains(Registration->Function), TEXT("Query `%hs` was registered twice."), Registration->Name);
	for (const TPair<FIoHash, TUniquePtr<FQueryRegistration>>& Existing : Registrations)
	{
		checkf(FCStringAnsi::Strcmp(Existing.Value->Name, Registration->Name) != 0, TEXT("Two queries are registered as `%hs`."), Registration->Name);
	}

	RegistrationsByAddress.Add(Registration->Function, Registration.Get());
	const FIoHash BaseIdentity = Registration->BaseIdentity;
	return *Registrations.Add(BaseIdentity, MoveTemp(Registration));
}

const FQueryRegistration& FQuerySession::FindQueryRegistrationByAddress(UPTRINT Function)
{
	FQueryRegistration* const* Registration = RegistrationsByAddress.Find(Function);
	checkf(Registration != nullptr, TEXT("A query function was requested that no FQueryRegistrar registers."));

	return **Registration;
}

const FQueryRegistration* FQuerySession::FindRegistration(const FIoHash& BaseIdentity) const
{
	const TUniquePtr<FQueryRegistration>* Registration = Registrations.Find(BaseIdentity);
	return Registration != nullptr ? Registration->Get() : nullptr;
}

FQuerySession::~FQuerySession()
{
	check(GCurrentQuerySession == this);
	GCurrentQuerySession = nullptr;

	DestroyLiveObjects();
}

void FQuerySession::DestroyLiveObjects()
{
	for (TPair<FIoHash, FHandleEntry>& Handle : Handles)
	{
		if (Handle.Value.Object != nullptr)
		{
			Handle.Value.Type->Destroy(Handle.Value.Object);
			FMemory::Free(Handle.Value.Object);
			Handle.Value.Object = nullptr;
		}
	}
}

void FQuerySession::BeginSession(TConstArrayView<FIoHash> ChangedExternalQueries)
{
	check(SuspectChecks.IsEmpty() && PendingQueries.IsEmpty() && WaitingForDependency.IsEmpty() && ReadyToExecute.IsEmpty());

	RegisterQueries();

	DestroyLiveObjects();
	InvalidateQueries(ExecutionRecords, Handles, SchemaTypes, Registrations, TSet<FIoHash>(ChangedExternalQueries));
}

TArray<FExternalQuery> FQuerySession::GetExternalQueries() const
{
	TArray<FExternalQuery> Queries;
	for (const TPair<FIoHash, TUniquePtr<FExecutionRecord>>& Pair : ExecutionRecords)
	{
		const FExecutionRecord& Record = *Pair.Value;
		if (Record.State != EQueryExecutionState::Completed)
		{
			continue;
		}

		const FQueryRegistration* Registration = FindRegistration(Record.Request.BaseIdentity);
		check(Registration != nullptr);
		if (Registration->GetValidation() == EQueryValidation::External)
		{
			Queries.Add(FExternalQuery{Record.Request.Identity, Record.Request.BaseIdentity, MakeHandleIdentity(Record.Request.Identity, 0), MakeMemoryView(Record.Request.Arguments)});
		}
	}
	return Queries;
}

void FQuerySession::Execute(const TQueryHandleUntyped& Target)
{
	check(!Target.Identity.IsZero());
	DemandHandle(Target.Identity);

	AdvanceSuspectChecks();
	StartReadyPendingQueries();

	while (!ReadyToExecute.IsEmpty())
	{
		TUniquePtr<FExecutingQuery> Executing = MoveTemp(ReadyToExecute[0]);
		ReadyToExecute.RemoveAt(0);

		Executing->Context.WaitingOnIdentity = FIoHash();
		Executing->Context.FilledIdentities.Reset();

		const uint64 TraceId = GetTraceId(*Executing);
		QueryTrace::Resume(TraceId);
		{
			TGuardValue<IQueryContext*> CurrentContextGuard(GCurrentQueryContext, &Executing->Context);
			Executing->Fiber.Resume();
		}

		if (Executing->Fiber.IsFinished())
		{
			QueryTrace::End(TraceId);

			Executing->Record.State = EQueryExecutionState::Completed;
			++QueryCounters.FindOrAdd(Executing->Record.Request.BaseIdentity).NumRun;

			OrphanHandles(Executing->Record.CreatedHandles, Executing->Context.CreatedHandles);
			Executing->Record.CreatedHandles = MoveTemp(Executing->Context.CreatedHandles);

			FQueryResult& Result = Executing->Record.Result;
			Result = FQueryResult();
			Result.ReuseResult = Executing->Registration.GetReuseResult();

			const auto RecordSlot = [this, &Executing](const FIoHash& OwnIdentity, uint32 Index, const ANSICHAR* What, TArray<FIoHash>& OutForwards, TArray<FIoHash>& OutContentHashes)
			{
				// The slot's own state: one that was forwarded may not have a value yet.
				const FHandleEntry& OwnHandle = GetHandleEntry(OwnIdentity);
				const FIoHash ForwardedTo = OwnHandle.ForwardedTo;
				checkf(OwnHandle.State == EDataItemState::Finalized, TEXT("Query %hs returned without finalizing %hs %u, %s."), Executing->Registration.Name, What, Index, *LexToString(OwnIdentity));

				OutForwards.Add(ForwardedTo);
				OutContentHashes.Add(ForwardedTo.IsZero() ? GetDataItemContentHash(OwnIdentity) : FIoHash());
				Executing->Context.OpenedHandles.RemoveAll([&OwnIdentity](const FOpenedHandle& Opened) { return Opened.Identity == OwnIdentity; });
			};

			for (int32 Index = 0; Index < Executing->Record.CreatedHandles.Num(); ++Index)
			{
				const FIoHash OwnIdentity = Executing->Record.CreatedHandles[Index];
				RecordSlot(OwnIdentity, static_cast<uint32>(Index), "its handle", Result.HandleForwards, Result.HandleContentHashes);
				RecordSlot(MakeMetadataIdentity(OwnIdentity), static_cast<uint32>(Index), "the metadata of its handle", Result.MetadataForwards, Result.MetadataContentHashes);
			}
			Result.OpenedHandles = MoveTemp(Executing->Context.OpenedHandles);

			for (const FDataItemType* Type : Executing->Context.OpenedTypes)
			{
				const FOpenedSchema& Opened = Result.OpenedSchemas.Add_GetRef(FOpenedSchema{Type->GetTypeName(), Type->GetSchemaHash()});
				SchemaTypes.Add(Opened.TypeName, Type);
			}
		}

		const TArray<FIoHash> FilledIdentities = MoveTemp(Executing->Context.FilledIdentities);

		if (!Executing->Fiber.IsFinished())
		{
			QueryTrace::Suspend(TraceId);

			checkf(!Executing->Context.WaitingOnIdentity.IsZero(), TEXT("A query suspended without a handle to wait on."));

			Executing->WaitingOnIdentity = Executing->Context.WaitingOnIdentity;
			if (WaitOnForwardEnd(*Executing))
			{
				WaitingForDependency.Add(MoveTemp(Executing));
			}
			else
			{
				QueryTrace::Wake(TraceId);
				ReadyToExecute.Add(MoveTemp(Executing));
			}
		}

		WakeWaitingQueries(FilledIdentities);
		AdvanceSuspectChecks();
		StartReadyPendingQueries();
	}

	checkf(SuspectChecks.IsEmpty() && PendingQueries.IsEmpty() && WaitingForDependency.IsEmpty(), TEXT("%d checked, %d pending and %d suspended queries, and none can go on: each waits for a handle that nothing fills in."), SuspectChecks.Num(), PendingQueries.Num(), WaitingForDependency.Num());
	check(GetDataItemState(Target.Identity) == EDataItemState::Finalized);
}

void FQuerySession::StartReadyPendingQueries()
{
	for (int32 Index = 0; Index < PendingQueries.Num();)
	{
		FExecutionRecord& Record = *PendingQueries[Index];
		if (AreInputsFilled(Record.Request))
		{
			Record.State = EQueryExecutionState::Executing;
			const FQueryRegistration* Registration = FindRegistration(Record.Request.BaseIdentity);
			check(Registration != nullptr);
			const TUniquePtr<FExecutingQuery>& Executing = ReadyToExecute.Add_GetRef(MakeUnique<FExecutingQuery>(Record, *this, *Registration, FiberPool));
			QueryTrace::Start(GetTraceId(*Executing), Registration->Name);
			PendingQueries.RemoveAt(Index);
		}
		else
		{
			++Index;
		}
	}
}

bool FQuerySession::WaitOnForwardEnd(FExecutingQuery& Query)
{
	const FHandleEntry* Handle = &GetHandleEntry(Query.WaitingOnIdentity);
	while (!Handle->ForwardedTo.IsZero())
	{
		Query.WaitingOnIdentity = Handle->ForwardedTo;
		Handle = &GetHandleEntry(Query.WaitingOnIdentity);
	}

	if (Handle->State == EDataItemState::Finalized)
	{
		return false;
	}

	checkf(Handle->State != EDataItemState::Orphaned, TEXT("Handle %ls is orphaned: the query that made it ran again and did not make it."), *LexToString(Query.WaitingOnIdentity));
	checkf(Handle->ProducingQuery != Query.Record.Request.Identity, TEXT("A query read handle %ls, which is forwarded to one it produces and has not finalized."), *LexToString(Query.WaitingOnIdentity));

	// Nothing else may have demanded the handle.
	DemandHandle(Query.WaitingOnIdentity);
	return true;
}

void FQuerySession::WakeWaitingQueries(const TArray<FIoHash>& FilledIdentities)
{
	for (int32 Index = 0; Index < WaitingForDependency.Num();)
	{
		if (FilledIdentities.Contains(WaitingForDependency[Index]->WaitingOnIdentity) && !WaitOnForwardEnd(*WaitingForDependency[Index]))
		{
			QueryTrace::Wake(GetTraceId(*WaitingForDependency[Index]));
			ReadyToExecute.Add(MoveTemp(WaitingForDependency[Index]));
			WaitingForDependency.RemoveAt(Index);
		}
		else
		{
			++Index;
		}
	}
}

bool FQuerySession::AreInputsFilled(const FQueryRequest& Request)
{
	for (const FIoHash& InputIdentity : Request.InputHandleDependencies)
	{
		if (GetDataItemState(InputIdentity) != EDataItemState::Finalized)
		{
			return false;
		}
	}
	return true;
}

EQueryExecutionState FQuerySession::GetQueryExecutionState(const FIoHash& QueryIdentity)
{
	const TUniquePtr<FExecutionRecord>* Record = ExecutionRecords.Find(QueryIdentity);
	return Record != nullptr ? (*Record)->State : EQueryExecutionState::NotRequested;
}

void FQuerySession::CreateHandle(const FIoHash& Identity, const FIoHash& ProducingQuery)
{
	check(!Identity.IsZero() && !Handles.Contains(Identity));

	FHandleEntry Handle;
	Handle.ProducingQuery = ProducingQuery;
	Handles.Add(Identity, Handle);
	Handles.Add(MakeMetadataIdentity(Identity), Handle);
}

void FQuerySession::CreateDataItem(const FIoHash& Identity, const FIoHash& ProducingQuery)
{
	if (FHandleEntry* Existing = Handles.Find(Identity))
	{
		// The query ran before and made this handle then. Invalidation cleared it, or a run that did not make it orphaned it.
		check(Existing->ProducingQuery == ProducingQuery && Existing->State != EDataItemState::Finalized);
		Existing->State = EDataItemState::Pending;
		Handles.FindChecked(MakeMetadataIdentity(Identity)).State = EDataItemState::Pending;
		return;
	}

	CreateHandle(Identity, ProducingQuery);
}

FQueryCounters FQuerySession::GetQueryCounters() const
{
	FQueryCounters Total;
	for (const TPair<FIoHash, FQueryCounters>& Query : QueryCounters)
	{
		Total = Total + Query.Value;
	}
	return Total;
}

TArray<FNamedQueryCounters> FQuerySession::GetQueryCountersByName() const
{
	TArray<FNamedQueryCounters> Queries;
	for (const TPair<FIoHash, FQueryCounters>& Query : QueryCounters)
	{
		const FQueryRegistration* Registration = FindRegistration(Query.Key);
		check(Registration != nullptr);
		Queries.Add(FNamedQueryCounters{Registration->Name, Query.Value});
	}

	Queries.Sort([](const FNamedQueryCounters& A, const FNamedQueryCounters& B)
	{
		return FCStringAnsi::Strcmp(A.Name, B.Name) < 0;
	});
	return Queries;
}

void FQuerySession::CountReusedRequest(const FIoHash& QueryIdentity)
{
	const FExecutionRecord& Record = *ExecutionRecords.FindChecked(QueryIdentity);
	FQueryCounters& Counters = QueryCounters.FindOrAdd(Record.Request.BaseIdentity);
	if (Record.State == EQueryExecutionState::Completed)
	{
		++Counters.NumReusedFinished;
	}
	else
	{
		++Counters.NumReusedInProgress;
	}
}

void FQuerySession::FinalizeDataItem(const FIoHash& Identity, TArray64<uint8>&& Saved, const FDataItemType* Type)
{
	check(Type != nullptr);

	FHandleEntry& Handle = GetPendingHandleEntry(Identity);

	Handle.Type = Type;
	Handle.SchemaHash = Type->GetSchemaHash();
	FinalizeWithContent(Handle, MoveTemp(Saved));
	CheckContentResaves(Handle, Identity);
}

void FQuerySession::CheckContentResaves(const FHandleEntry& Handle, const FIoHash& Identity)
{
	if (!CVarPedanticContentHash.GetValueOnAnyThread())
	{
		return;
	}

	TArray64<uint8> BlobAgain;
	if (!Handle.Type->Resave(MakeMemoryView(Contents.FindChecked(Handle.ContentHash)), BlobAgain))
	{
		UE_LOGF(LogVerseQuerySession, Error, "Handle %ls: the saved value could not be loaded back.", *LexToString(Identity));
		return;
	}

	const FIoHash HashAgain = FIoHash::HashBuffer(BlobAgain.GetData(), static_cast<uint64>(BlobAgain.Num()));
	if (HashAgain != Handle.ContentHash)
	{
		UE_LOGF(LogVerseQuerySession, Error, "Handle %ls: the value does not survive a save and load. Content hash %ls, after loading and saving again %ls.",
			*LexToString(Identity), *LexToString(Handle.ContentHash), *LexToString(HashAgain));
	}
}

void FQuerySession::FinalizeDataItemBytes(const FIoHash& Identity, TArray64<uint8>&& Bytes)
{
	FHandleEntry& Handle = GetPendingHandleEntry(Identity);

	FinalizeWithContent(Handle, MoveTemp(Bytes));
}

void FQuerySession::FinalizeWithContent(FHandleEntry& Handle, TArray64<uint8>&& Bytes)
{
	Handle.ContentHash = FIoHash::HashBuffer(Bytes.GetData(), static_cast<uint64>(Bytes.Num()));
	Handle.State = EDataItemState::Finalized;

	if (!Contents.Contains(Handle.ContentHash))
	{
		Contents.Add(Handle.ContentHash, MoveTemp(Bytes));
	}
}

void FQuerySession::FinalizeEmptyDataItem(const FIoHash& Identity)
{
	FHandleEntry& Handle = GetPendingHandleEntry(Identity);

	Handle.State = EDataItemState::Finalized;
}

void FQuerySession::ForwardDataItem(const FIoHash& Identity, const FIoHash& Target)
{
	FHandleEntry& Handle = GetPendingHandleEntry(Identity);

	for (FIoHash Link = Target; !Link.IsZero(); Link = GetHandleEntry(Link).ForwardedTo)
	{
		checkf(Link != Identity, TEXT("Handle %ls was forwarded to itself, through %ls."), *LexToString(Identity), *LexToString(Target));
	}

	Handle.ForwardedTo = Target;
	Handle.State = EDataItemState::Finalized;

	// Those that asked for this handle did so before it had a forward.
	if (Handle.bDemanded)
	{
		DemandHandle(Target);
	}
}

void FQuerySession::DemandDataItem(const FIoHash& Identity)
{
	DemandHandle(Identity);
}

FIoHash FQuerySession::GetDataItemForward(const FIoHash& Identity)
{
	return GetHandleEntry(Identity).ForwardedTo;
}

EDataItemState FQuerySession::GetDataItemState(const FIoHash& Identity)
{
	return GetForwardedHandleEntry(Identity).State;
}

FIoHash FQuerySession::GetDataItemProducingQuery(const FIoHash& Identity)
{
	return GetHandleEntry(Identity).ProducingQuery;
}

FDataItemRead FQuerySession::ReadDataItem(const FIoHash& Identity, const FDataItemType* ReaderType)
{
	FDataItemRead Read;
	FHandleEntry& Handle = GetForwardedHandleEntry(Identity, &Read.bForwarded);

	Read.State = Handle.State;
	if (Handle.State == EDataItemState::Finalized)
	{
		Read.ContentHash = Handle.ContentHash;
		if (ReaderType != nullptr && !Handle.ContentHash.IsZero())
		{
			Read.Object = GetLiveObject(Handle, Identity, ReaderType);
		}
	}
	return Read;
}

void* FQuerySession::GetLiveObject(FHandleEntry& Handle, const FIoHash& Identity, const FDataItemType* ReaderType)
{
	// The value is read as the type it was finalized as, or as one of that type's declared bases.
	bool bReadableAsType = false;
	for (const FDataItemType* Type = Handle.Type; Type != nullptr && !bReadableAsType; Type = Type->GetBase())
	{
		bReadableAsType = Type == ReaderType;
	}
	checkf(bReadableAsType, TEXT("Handle %s holds %s and was read as %s."), *LexToString(Identity), Handle.Type != nullptr ? *Handle.Type->GetTypeName() : TEXT("raw bytes"), *ReaderType->GetTypeName());

	if (Handle.Object == nullptr)
	{
		checkf(Handle.SchemaHash == Handle.Type->GetSchemaHash(), TEXT("Handle %s: the value was saved with another schema of %s."), *LexToString(Identity), *Handle.Type->GetTypeName());

		if (Handle.Type->IsPacked())
		{
			// Read where it is. The bytes of a content do not move, and are not a live object to destroy.
			return Contents.FindChecked(Handle.ContentHash).GetData();
		}

		Handle.Object = Handle.Type->Load(MakeMemoryView(Contents.FindChecked(Handle.ContentHash)));
		checkf(Handle.Object != nullptr, TEXT("Handle %s: the saved value could not be loaded."), *LexToString(Identity));
	}
	return Handle.Object;
}

FMemoryView FQuerySession::GetDataItemBytes(const FIoHash& Identity)
{
	const FHandleEntry& Handle = GetFinalizedHandleEntry(Identity);
	checkf(Handle.Type == nullptr, TEXT("Handle %ls holds a typed value, not raw bytes."), *LexToString(Identity));
	return Handle.ContentHash.IsZero() ? FMemoryView() : MakeMemoryView(Contents.FindChecked(Handle.ContentHash));
}

FIoHash FQuerySession::GetDataItemContentHash(const FIoHash& Identity)
{
	return GetFinalizedHandleEntry(Identity).ContentHash;
}

FHandleEntry& FQuerySession::GetHandleEntry(const FIoHash& Identity)
{
	FHandleEntry* Handle = Handles.Find(Identity);
	checkf(Handle != nullptr, TEXT("Handle %ls does not exist."), *LexToString(Identity));
	return *Handle;
}

FHandleEntry& FQuerySession::GetPendingHandleEntry(const FIoHash& Identity)
{
	FHandleEntry& Handle = GetHandleEntry(Identity);
	checkf(Handle.State == EDataItemState::Pending, TEXT("Handle %ls was finalized twice."), *LexToString(Identity));
	return Handle;
}

void FQuerySession::OrphanHandles(const TArray<FIoHash>& OldHandles, const TArray<FIoHash>& NewHandles)
{
	if (OldHandles.IsEmpty())
	{
		return;
	}

	const TSet<FIoHash> Kept(NewHandles);
	for (const FIoHash& OldIdentity : OldHandles)
	{
		if (Kept.Contains(OldIdentity))
		{
			continue;
		}

		for (const FIoHash& Identity : {OldIdentity, MakeMetadataIdentity(OldIdentity)})
		{
			FHandleEntry& Handle = Handles.FindChecked(Identity);
			check(Handle.State == EDataItemState::Pending && Handle.Object == nullptr);
			Handle.State = EDataItemState::Orphaned;
			Handle.bDemanded = false;

			for (const TUniquePtr<FExecutingQuery>& Waiting : WaitingForDependency)
			{
				checkf(Waiting->WaitingOnIdentity != Identity, TEXT("Query %hs waits on handle %ls, which is orphaned: the query that made it ran again and did not make it."), Waiting->Registration.Name, *LexToString(Identity));
			}
		}
	}
}

FHandleEntry& FQuerySession::GetForwardedHandleEntry(const FIoHash& Identity, bool* bOutForwarded)
{
	const auto GetLink = [this](const FIoHash& Link) -> FHandleEntry*
	{
		FHandleEntry* Handle = &GetHandleEntry(Link);
		checkf(Handle->State != EDataItemState::Orphaned, TEXT("Handle %ls is orphaned: the query that made it ran again and did not make it."), *LexToString(Link));
		return Handle;
	};

	FHandleEntry* Handle = GetLink(Identity);
	if (bOutForwarded != nullptr)
	{
		*bOutForwarded = !Handle->ForwardedTo.IsZero();
	}
	while (!Handle->ForwardedTo.IsZero())
	{
		Handle = GetLink(Handle->ForwardedTo);
	}
	return *Handle;
}

FHandleEntry& FQuerySession::GetFinalizedHandleEntry(const FIoHash& Identity)
{
	FHandleEntry& Handle = GetForwardedHandleEntry(Identity);
	checkf(Handle.State == EDataItemState::Finalized, TEXT("Handle %ls was read before it was finalized."), *LexToString(Identity));
	return Handle;
}

void FQuerySession::AddQuery(FQueryRequest&& Query)
{
	check(!ExecutionRecords.Contains(Query.Identity));

	CreateHandle(MakeHandleIdentity(Query.Identity, 0), Query.Identity);

	const FIoHash Identity = Query.Identity;
	TUniquePtr<FExecutionRecord>& Record = ExecutionRecords.Add(Identity, MakeUnique<FExecutionRecord>());
	Record->Request = MoveTemp(Query);
}

void FQuerySession::DemandQuery(const FIoHash& QueryIdentity)
{
	FExecutionRecord& Record = *ExecutionRecords.FindChecked(QueryIdentity);
	switch (Record.State)
	{
	case EQueryExecutionState::Requested:
	case EQueryExecutionState::Stale:
		QueueToRun(Record);
		break;
	case EQueryExecutionState::Suspect:
		Record.State = EQueryExecutionState::Checking;
		SuspectChecks.Add(FSuspectCheck{&Record});
		break;
	case EQueryExecutionState::NotRequested:
	case EQueryExecutionState::Queued:
	case EQueryExecutionState::Executing:
	case EQueryExecutionState::Completed:
	case EQueryExecutionState::Checking:
		break;
	}
}

void FQuerySession::QueueToRun(FExecutionRecord& Record)
{
	Record.State = EQueryExecutionState::Queued;
	PendingQueries.Add(&Record);

	for (const FIoHash& InputIdentity : Record.Request.InputHandleDependencies)
	{
		DemandHandle(InputIdentity);
	}
}

void FQuerySession::DemandHandle(const FIoHash& HandleIdentity)
{
	FIoHash NextLink;
	for (FIoHash Link = HandleIdentity; !Link.IsZero(); Link = NextLink)
	{
		FHandleEntry& Handle = GetHandleEntry(Link);
		Handle.bDemanded = true;
		NextLink = Handle.ForwardedTo;

		DemandQuery(Handle.ProducingQuery);
	}
}

void FQuerySession::AdvanceSuspectChecks()
{
	// A check that completes finalizes handles that others may be stopped at, so go round until none completes.
	bool bCompletedAny = true;
	while (bCompletedAny)
	{
		bCompletedAny = false;

		// Requesting a handle can add a check, so SuspectChecks may grow inside the loop.
		for (int32 Index = 0; Index < SuspectChecks.Num();)
		{
			FExecutionRecord& Record = *SuspectChecks[Index].Record;
			const FQueryResult& Result = Record.Result;

			bool bWaiting = false;
			bool bChanged = false;
			int32 NumOpensChecked = SuspectChecks[Index].NumOpensChecked;
			for (; NumOpensChecked < Result.OpenedHandles.Num(); ++NumOpensChecked)
			{
				const FOpenedHandle& Opened = Result.OpenedHandles[NumOpensChecked];
				DemandHandle(Opened.Identity);

				const FHandleEntry& Handle = GetForwardedHandleEntry(Opened.Identity);
				if (Handle.State != EDataItemState::Finalized)
				{
					bWaiting = true;
					break;
				}
				const bool bContentChanged = Opened.bDependsOnContent && Handle.ContentHash != Opened.ContentHash;
				const bool bEmptinessChanged = Opened.bDependsOnEmptiness && Handle.ContentHash.IsZero() != Opened.ContentHash.IsZero();
				if (bContentChanged || bEmptinessChanged)
				{
					bChanged = true;
					break;
				}
			}

			if (bWaiting)
			{
				SuspectChecks[Index].NumOpensChecked = NumOpensChecked;
				++Index;
				continue;
			}

			SuspectChecks.RemoveAt(Index);

			if (bChanged)
			{
				Record.Result = FQueryResult();
				QueueToRun(Record);
				continue;
			}

			// Nothing is loaded: the handles are bound to content that is already stored, or forwarded as they were.
			TArray<FIoHash> BoundIdentities;
			const auto BindSlot = [this, &BoundIdentities](const FIoHash& Identity, const FIoHash& ContentHash, const FIoHash& ForwardedTo)
			{
				FHandleEntry& Handle = GetHandleEntry(Identity);
				check(Handle.State == EDataItemState::Pending);

				Handle.ContentHash = ContentHash;
				Handle.ForwardedTo = ForwardedTo;
				Handle.State = EDataItemState::Finalized;
				BoundIdentities.Add(Identity);

				// Those that asked for this handle did so before it had a forward.
				if (Handle.bDemanded)
				{
					DemandHandle(ForwardedTo);
				}
			};

			for (int32 HandleIndex = 0; HandleIndex < Record.CreatedHandles.Num(); ++HandleIndex)
			{
				const FIoHash& Identity = Record.CreatedHandles[HandleIndex];
				BindSlot(Identity, Result.HandleContentHashes[HandleIndex], Result.HandleForwards[HandleIndex]);
				BindSlot(MakeMetadataIdentity(Identity), Result.MetadataContentHashes[HandleIndex], Result.MetadataForwards[HandleIndex]);
			}

			Record.State = EQueryExecutionState::Completed;
			++QueryCounters.FindOrAdd(Record.Request.BaseIdentity).NumRevalidated;
			WakeWaitingQueries(BoundIdentities);
			bCompletedAny = true;
		}
	}
}
