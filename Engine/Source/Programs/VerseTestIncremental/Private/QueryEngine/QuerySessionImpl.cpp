// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QuerySessionImpl.h"

#include "QueryEngine/QueryInvalidation.h"
#include "QueryEngine/QueryRegistry.h"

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

FQueryHash IQuerySession::MakeQueryOutputIdentity(const FQueryHash& QueryIdentity)
{
	return MakeHandleIdentity(QueryIdentity, 0);
}

FQuerySession::FQuerySession(IQueryFileSystem& InFileSystem)
	: FileSystem(InFileSystem)
	, Executor(*this)
{
	check(GCurrentQuerySession == nullptr);
	GCurrentQuerySession = this;
}

bool FQuerySession::RegisterQueries()
{
	// Each is started over by the registrar that registers it
	TMap<const FQueryRegistration*, FQueryHash> ReuseResultsBefore;
	ReuseResultsBefore.Reserve(Registrations.Num());
	for (const TPair<FQueryHash, TUniquePtr<FQueryRegistration>>& Registration : Registrations)
	{
		ReuseResultsBefore.Add(Registration.Value.Get(), Registration.Value->GetReuseResult());
	}

	bRegistering = true;
	for (const FQueryRegistrar* Registrar = FQueryRegistrar::GetFirst(); Registrar != nullptr; Registrar = Registrar->Next)
	{
		Registrar->RegisterQueries(*this);
	}
	bRegistering = false;

	for (const TPair<FQueryHash, TUniquePtr<FQueryRegistration>>& Registration : Registrations)
	{
		// Still finalized from the time before: nothing registered it this time
		checkf(!Registration.Value->IsFinalized(), TEXT("Query %hs was registered before and is not any more."), Registration.Value->Name);

		Registration.Value->Finalize();
	}

	for (const TPair<const FQueryRegistration*, FQueryHash>& Before : ReuseResultsBefore)
	{
		if (Before.Key->GetReuseResult() != Before.Value)
		{
			return true;
		}
	}
	return false;
}

bool FQuerySession::UpdateSchemaHashes()
{
	bool bChanged = false;
	for (TPair<const FDataItemType*, FQueryHash>& SchemaHash : SchemaHashes)
	{
		const FQueryHash HashNow = SchemaHash.Key->GetSchemaHash();
		if (HashNow != SchemaHash.Value)
		{
			SchemaHash.Value = HashNow;
			bChanged = true;
		}
	}
	return bChanged;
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
	for (const TPair<FQueryHash, TUniquePtr<FQueryRegistration>>& Existing : Registrations)
	{
		checkf(FCStringAnsi::Strcmp(Existing.Value->Name, Registration->Name) != 0, TEXT("Two queries are registered as `%hs`."), Registration->Name);
	}

	RegistrationsByAddress.Add(Registration->Function, Registration.Get());
	const FQueryHash BaseIdentity = Registration->BaseIdentity;
	return *Registrations.Add(BaseIdentity, MoveTemp(Registration));
}

const FQueryRegistration& FQuerySession::FindQueryRegistrationByAddress(UPTRINT Function)
{
	FQueryRegistration* const* Registration = RegistrationsByAddress.Find(Function);
	checkf(Registration != nullptr, TEXT("A query function was requested that no FQueryRegistrar registers."));

	return **Registration;
}

const FQueryRegistration* FQuerySession::FindRegistration(const FQueryHash& BaseIdentity) const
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
	for (TPair<FQueryHash, FHandleEntry>& Handle : Handles)
	{
		if (Handle.Value.Object != nullptr)
		{
			Handle.Value.Type->Destroy(Handle.Value.Object);
			FMemory::Free(Handle.Value.Object);
			Handle.Value.Object = nullptr;
		}
	}
}

void FQuerySession::BeginSession(TConstArrayView<FQueryHash> ChangedExternalQueries)
{
	check(NumChecking == 0 && NumQueued == 0 && !Executor.HasReadyQuery() && Executor.GetNumWaitingQueries() == 0);

	const bool bReuseResultChanged = RegisterQueries();
	const bool bSchemaHashChanged = UpdateSchemaHashes();

	DestroyLiveObjects();
	InvalidateQueries(ExecutionRecords, Handles, SchemaTypes, Registrations, ChangedExternalQueries, bReuseResultChanged || bSchemaHashChanged);
}

TArray<FExternalQuery> FQuerySession::GetExternalQueries() const
{
	TArray<FExternalQuery> Queries;
	for (const FExecutionRecord* ExternalRecord : ExternalRecords)
	{
		const FExecutionRecord& Record = *ExternalRecord;
		if (Record.State != EQueryExecutionState::Completed)
		{
			continue;
		}

		const FQueryRegistration* Registration = FindRegistration(Record.Request.BaseIdentity);
		check(Registration != nullptr);

		// It may have been registered again since, as a query that is not external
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

	AdvanceRecords();

	while (Executor.HasReadyQuery())
	{
		FQueryRunOutcome Outcome = Executor.RunNextQuery();

		if (Outcome.bFinished)
		{
			FExecutionRecord& Record = *ExecutionRecords.FindChecked(Outcome.QueryIdentity);
			const FQueryRegistration* Registration = FindRegistration(Record.Request.BaseIdentity);
			check(Registration != nullptr);

			Record.State = EQueryExecutionState::Completed;
			++QueryCounters.FindOrAdd(Record.Request.BaseIdentity).NumRun;

			if (Registration->GetValidation() == EQueryValidation::External && !Record.bListedAsExternal)
			{
				Record.bListedAsExternal = true;
				ExternalRecords.Add(&Record);
			}

			OrphanHandles(Record.CreatedHandles, Outcome.CreatedHandles);
			Record.CreatedHandles = MoveTemp(Outcome.CreatedHandles);

			// A query that runs has no result: it was dropped when the query was invalidated, or when its check found a change
			check(Record.OpenerLinks.IsEmpty());

			FQueryResult& Result = Record.Result;
			Result = FQueryResult();
			Result.ReuseResult = Registration->GetReuseResult();

			// A query does not depend on what it made itself
			Outcome.OpenedHandles.RemoveAll([this, &Record](const FOpenedHandle& Opened)
			{
				return GetHandleEntry(Opened.Identity).ProducingQuery == Record.Request.Identity;
			});

			const auto RecordSlot = [this, Registration](const FQueryHash& OwnIdentity, uint32 Index, const ANSICHAR* What, TArray<FQueryHash>& OutForwards, TArray<FQueryHash>& OutContentHashes)
			{
				// The slot's own state: one that was forwarded may not have a value yet.
				const FHandleEntry& OwnHandle = GetHandleEntry(OwnIdentity);
				const FQueryHash ForwardedTo = OwnHandle.ForwardedTo;
				checkf(OwnHandle.State == EDataItemState::Finalized, TEXT("Query %hs returned without finalizing %hs %u, %s."), Registration->Name, What, Index, *LexToString(OwnIdentity));

				OutForwards.Add(ForwardedTo);
				OutContentHashes.Add(ForwardedTo.IsZero() ? GetDataItemContentHash(OwnIdentity) : FQueryHash());
			};

			for (int32 Index = 0; Index < Record.CreatedHandles.Num(); ++Index)
			{
				const FQueryHash OwnIdentity = Record.CreatedHandles[Index];
				RecordSlot(OwnIdentity, static_cast<uint32>(Index), "its handle", Result.HandleForwards, Result.HandleContentHashes);
				RecordSlot(MakeMetadataIdentity(OwnIdentity), static_cast<uint32>(Index), "the metadata of its handle", Result.MetadataForwards, Result.MetadataContentHashes);
			}
			Result.OpenedHandles = MoveTemp(Outcome.OpenedHandles);
			LinkOpenedHandles(Record, Handles);

			for (const FDataItemType* Type : Outcome.OpenedTypes)
			{
				const FOpenedSchema& Opened = Result.OpenedSchemas.Add_GetRef(FOpenedSchema{Type->GetTypeName(), Type->GetSchemaHash()});
				SchemaTypes.Add(Opened.TypeName, Type);
				SchemaHashes.Add(Type, Opened.Hash);
			}
		}

		AdvanceRecords();
	}

	checkf(NumChecking == 0 && NumQueued == 0 && Executor.GetNumWaitingQueries() == 0, TEXT("%d checked, %d pending and %d suspended queries, and none can go on: each waits for a handle that nothing fills in."), NumChecking, NumQueued, Executor.GetNumWaitingQueries());
	check(GetDataItemState(Target.Identity) == EDataItemState::Finalized);
}

EQueryExecutionState FQuerySession::GetQueryExecutionState(const FQueryHash& QueryIdentity)
{
	const TUniquePtr<FExecutionRecord>* Record = ExecutionRecords.Find(QueryIdentity);
	return Record != nullptr ? (*Record)->State : EQueryExecutionState::NotRequested;
}

void FQuerySession::CreateHandle(const FQueryHash& Identity, const FQueryHash& ProducingQuery)
{
	check(!Identity.IsZero() && !Handles.Contains(Identity));

	FHandleEntry Handle;
	Handle.ProducingQuery = ProducingQuery;
	Handles.Add(Identity, Handle);
	Handles.Add(MakeMetadataIdentity(Identity), Handle);
}

void FQuerySession::CreateDataItem(const FQueryHash& Identity, const FQueryHash& ProducingQuery)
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
	for (const TPair<FQueryHash, FQueryCounters>& Query : QueryCounters)
	{
		Total = Total + Query.Value;
	}
	return Total;
}

TArray<FNamedQueryCounters> FQuerySession::GetQueryCountersByName() const
{
	TArray<FNamedQueryCounters> Queries;
	for (const TPair<FQueryHash, FQueryCounters>& Query : QueryCounters)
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

void FQuerySession::CountReusedRequest(const FQueryHash& QueryIdentity)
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

void FQuerySession::FinalizeDataItem(const FQueryHash& Identity, TArray64<uint8>&& Saved, const FDataItemType* Type)
{
	check(Type != nullptr);

	FHandleEntry& Handle = GetPendingHandleEntry(Identity);

	Handle.Type = Type;
	Handle.SchemaHash = Type->GetSchemaHash();
	SchemaHashes.Add(Type, Handle.SchemaHash);
	FinalizeWithContent(Handle, MoveTemp(Saved));
	CheckContentResaves(Handle, Identity);
	OnHandleBound(Identity);
}

void FQuerySession::CheckContentResaves(const FHandleEntry& Handle, const FQueryHash& Identity)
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

	const FQueryHash HashAgain = FQueryHash::HashBuffer(BlobAgain.GetData(), static_cast<uint64>(BlobAgain.Num()));
	if (HashAgain != Handle.ContentHash)
	{
		UE_LOGF(LogVerseQuerySession, Error, "Handle %ls: the value does not survive a save and load. Content hash %ls, after loading and saving again %ls.",
			*LexToString(Identity), *LexToString(Handle.ContentHash), *LexToString(HashAgain));
	}
}

void FQuerySession::FinalizeDataItemBytes(const FQueryHash& Identity, TArray64<uint8>&& Bytes)
{
	FHandleEntry& Handle = GetPendingHandleEntry(Identity);

	FinalizeWithContent(Handle, MoveTemp(Bytes));
	OnHandleBound(Identity);
}

void FQuerySession::FinalizeWithContent(FHandleEntry& Handle, TArray64<uint8>&& Bytes)
{
	Handle.ContentHash = FQueryHash::HashBuffer(Bytes.GetData(), static_cast<uint64>(Bytes.Num()));
	Handle.State = EDataItemState::Finalized;

	if (!Contents.Contains(Handle.ContentHash))
	{
		Contents.Add(Handle.ContentHash, MoveTemp(Bytes));
	}
}

void FQuerySession::FinalizeEmptyDataItem(const FQueryHash& Identity)
{
	FHandleEntry& Handle = GetPendingHandleEntry(Identity);

	Handle.State = EDataItemState::Finalized;
	OnHandleBound(Identity);
}

void FQuerySession::OnHandleBound(const FQueryHash& Identity)
{
	Executor.NotifyHandleBound(Identity);

	FHandleEntry& Handle = GetHandleEntry(Identity);
	if (Handle.Waiting.IsEmpty())
	{
		return;
	}

	FHandleEntry& ResolvedHandle = GetForwardedHandleEntry(Identity);
	if (ResolvedHandle.State == EDataItemState::Finalized)
	{
		RecordsToAdvance.Append(MoveTemp(Handle.Waiting));
	}
	else
	{
		ResolvedHandle.Waiting.Append(MoveTemp(Handle.Waiting));
	}
}

void FQuerySession::ForwardDataItem(const FQueryHash& Identity, const FQueryHash& Target)
{
	FHandleEntry& Handle = GetPendingHandleEntry(Identity);

	for (FQueryHash Link = Target; !Link.IsZero(); Link = GetHandleEntry(Link).ForwardedTo)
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

	OnHandleBound(Identity);
}

void FQuerySession::DemandDataItem(const FQueryHash& Identity)
{
	DemandHandle(Identity);
}

FQueryHash FQuerySession::GetDataItemForward(const FQueryHash& Identity)
{
	return GetHandleEntry(Identity).ForwardedTo;
}

EDataItemState FQuerySession::GetDataItemState(const FQueryHash& Identity)
{
	return GetForwardedHandleEntry(Identity).State;
}

FQueryHash FQuerySession::GetDataItemProducingQuery(const FQueryHash& Identity)
{
	return GetHandleEntry(Identity).ProducingQuery;
}

FDataItemRead FQuerySession::ReadDataItem(const FQueryHash& Identity, const FDataItemType* ReaderType)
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

void* FQuerySession::GetLiveObject(FHandleEntry& Handle, const FQueryHash& Identity, const FDataItemType* ReaderType)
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

FMemoryView FQuerySession::GetDataItemBytes(const FQueryHash& Identity)
{
	const FHandleEntry& Handle = GetFinalizedHandleEntry(Identity);
	checkf(Handle.Type == nullptr, TEXT("Handle %ls holds a typed value, not raw bytes."), *LexToString(Identity));
	return Handle.ContentHash.IsZero() ? FMemoryView() : MakeMemoryView(Contents.FindChecked(Handle.ContentHash));
}

FQueryHash FQuerySession::GetDataItemContentHash(const FQueryHash& Identity)
{
	return GetFinalizedHandleEntry(Identity).ContentHash;
}

FHandleEntry& FQuerySession::GetHandleEntry(const FQueryHash& Identity)
{
	FHandleEntry* Handle = Handles.Find(Identity);
	checkf(Handle != nullptr, TEXT("Handle %ls does not exist."), *LexToString(Identity));
	return *Handle;
}

FHandleEntry& FQuerySession::GetPendingHandleEntry(const FQueryHash& Identity)
{
	FHandleEntry& Handle = GetHandleEntry(Identity);
	checkf(Handle.State == EDataItemState::Pending, TEXT("Handle %ls was finalized twice."), *LexToString(Identity));
	return Handle;
}

void FQuerySession::OrphanHandles(const TArray<FQueryHash>& OldHandles, const TArray<FQueryHash>& NewHandles)
{
	if (OldHandles.IsEmpty())
	{
		return;
	}

	const TSet<FQueryHash> Kept(NewHandles);
	for (const FQueryHash& OldIdentity : OldHandles)
	{
		if (Kept.Contains(OldIdentity))
		{
			continue;
		}

		for (const FQueryHash& Identity : {OldIdentity, MakeMetadataIdentity(OldIdentity)})
		{
			FHandleEntry& Handle = Handles.FindChecked(Identity);
			check(Handle.State == EDataItemState::Pending && Handle.Object == nullptr);
			checkf(Handle.Waiting.IsEmpty(), TEXT("A query waits on handle %ls, which is orphaned: the query that made it ran again and did not make it."), *LexToString(Identity));
			Handle.State = EDataItemState::Orphaned;
			Handle.bDemanded = false;
		}
	}
}

FHandleEntry& FQuerySession::GetForwardedHandleEntry(const FQueryHash& Identity, bool* bOutForwarded)
{
	const auto GetLink = [this](const FQueryHash& Link) -> FHandleEntry*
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

FHandleEntry& FQuerySession::GetFinalizedHandleEntry(const FQueryHash& Identity)
{
	FHandleEntry& Handle = GetForwardedHandleEntry(Identity);
	checkf(Handle.State == EDataItemState::Finalized, TEXT("Handle %ls was read before it was finalized."), *LexToString(Identity));
	return Handle;
}

void FQuerySession::AddQuery(FQueryRequest&& Query)
{
	check(!ExecutionRecords.Contains(Query.Identity));

	CreateHandle(MakeHandleIdentity(Query.Identity, 0), Query.Identity);

	const FQueryHash Identity = Query.Identity;
	TUniquePtr<FExecutionRecord>& Record = ExecutionRecords.Add(Identity, MakeUnique<FExecutionRecord>());
	Record->Request = MoveTemp(Query);
}

void FQuerySession::DemandQuery(const FQueryHash& QueryIdentity)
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
		Record.NextDependencyIndex = 0;
		++NumChecking;
		RecordsToAdvance.Add(Record);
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
	Record.NextDependencyIndex = 0;
	++NumQueued;
	RecordsToAdvance.Add(Record);

	for (const FQueryHash& InputIdentity : Record.Request.InputHandleDependencies)
	{
		DemandHandle(InputIdentity);
	}
}

void FQuerySession::DemandHandle(const FQueryHash& HandleIdentity)
{
	FQueryHash NextLink;
	for (FQueryHash Link = HandleIdentity; !Link.IsZero(); Link = NextLink)
	{
		FHandleEntry& Handle = GetHandleEntry(Link);
		Handle.bDemanded = true;
		NextLink = Handle.ForwardedTo;

		DemandQuery(Handle.ProducingQuery);
	}
}

void FQuerySession::AdvanceRecords()
{
	while (!RecordsToAdvance.IsEmpty())
	{
		FExecutionRecord& Record = RecordsToAdvance.RemoveFirst();
		switch (Record.State)
		{
		case EQueryExecutionState::Queued:
			AdvanceQueuedQuery(Record);
			break;
		case EQueryExecutionState::Checking:
			AdvanceSuspectCheck(Record);
			break;
		case EQueryExecutionState::NotRequested:
		case EQueryExecutionState::Requested:
		case EQueryExecutionState::Executing:
		case EQueryExecutionState::Completed:
		case EQueryExecutionState::Stale:
		case EQueryExecutionState::Suspect:
			checkNoEntry();
			break;
		}
	}
}

void FQuerySession::AdvanceQueuedQuery(FExecutionRecord& Record)
{
	const TArray<FQueryHash>& Inputs = Record.Request.InputHandleDependencies;
	for (; Record.NextDependencyIndex < Inputs.Num(); ++Record.NextDependencyIndex)
	{
		FHandleEntry& Handle = GetForwardedHandleEntry(Inputs[Record.NextDependencyIndex]);
		if (Handle.State != EDataItemState::Finalized)
		{
			Handle.Waiting.Add(Record);
			return;
		}
	}

	const FQueryRegistration* Registration = FindRegistration(Record.Request.BaseIdentity);
	check(Registration != nullptr);

	Record.State = EQueryExecutionState::Executing;
	--NumQueued;
	Executor.Start(Record.Request, *Registration);
}

void FQuerySession::AdvanceSuspectCheck(FExecutionRecord& Record)
{
	const FQueryResult& Result = Record.Result;

	bool bChanged = false;
	for (; Record.NextDependencyIndex < Result.OpenedHandles.Num() && !bChanged; ++Record.NextDependencyIndex)
	{
		const FOpenedHandle& Opened = Result.OpenedHandles[Record.NextDependencyIndex];

		// Requesting the handle can queue other queries, and other checks
		DemandHandle(Opened.Identity);

		FHandleEntry& Handle = GetForwardedHandleEntry(Opened.Identity);
		if (Handle.State != EDataItemState::Finalized)
		{
			Handle.Waiting.Add(Record);
			return;
		}

		const bool bContentChanged = Opened.bDependsOnContent && Handle.ContentHash != Opened.ContentHash;
		const bool bEmptinessChanged = Opened.bDependsOnEmptiness && Handle.ContentHash.IsZero() != Opened.ContentHash.IsZero();
		bChanged = bContentChanged || bEmptinessChanged;
	}

	--NumChecking;

	if (bChanged)
	{
		DropQueryResult(Record, Handles);
		QueueToRun(Record);
		return;
	}

	// Nothing is loaded: the handles are bound to content that is already stored, or forwarded as they were.
	const auto BindSlot = [this](const FQueryHash& Identity, const FQueryHash& ContentHash, const FQueryHash& ForwardedTo)
	{
		FHandleEntry& Handle = GetHandleEntry(Identity);
		check(Handle.State == EDataItemState::Pending);

		Handle.ContentHash = ContentHash;
		Handle.ForwardedTo = ForwardedTo;
		Handle.State = EDataItemState::Finalized;

		// Those that asked for this handle did so before it had a forward.
		if (Handle.bDemanded)
		{
			DemandHandle(ForwardedTo);
		}

		OnHandleBound(Identity);
	};

	for (int32 HandleIndex = 0; HandleIndex < Record.CreatedHandles.Num(); ++HandleIndex)
	{
		const FQueryHash& Identity = Record.CreatedHandles[HandleIndex];
		BindSlot(Identity, Result.HandleContentHashes[HandleIndex], Result.HandleForwards[HandleIndex]);
		BindSlot(MakeMetadataIdentity(Identity), Result.MetadataContentHashes[HandleIndex], Result.MetadataForwards[HandleIndex]);
	}

	Record.State = EQueryExecutionState::Completed;
	++QueryCounters.FindOrAdd(Record.Request.BaseIdentity).NumRevalidated;
}
