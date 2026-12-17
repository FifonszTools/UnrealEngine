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

FQueryRegistration& FQuerySession::FindQueryRegistrationByAddress(UPTRINT Function)
{
	FQueryRegistration* const* Registration = RegistrationsByAddress.Find(Function);
	checkf(Registration != nullptr, TEXT("A query function was requested that no FQueryRegistrar registers."));

	return **Registration;
}

FQuerySession::~FQuerySession()
{
	check(GCurrentQuerySession == this);
	GCurrentQuerySession = nullptr;

	DestroyLiveObjects();
}

void FQuerySession::DestroyLiveObjects()
{
	for (uint32 Value = 1; Value < Handles.Num(); ++Value)
	{
		FHandleEntry& Handle = Handles[FHandleIndex{Value}];
		if (Handle.Object != nullptr)
		{
			Handle.Type->Destroy(Handle.Object);
			FMemory::Free(Handle.Object);
			Handle.Object = nullptr;
		}
	}
}

void FQuerySession::BeginSession(TConstArrayView<FQueryHash> ChangedExternalQueries)
{
	check(NumChecking == 0 && NumQueued == 0 && !Executor.HasReadyQuery() && Executor.GetNumWaitingQueries() == 0);

	const bool bReuseResultChanged = RegisterQueries();
	const bool bSchemaHashChanged = UpdateSchemaHashes();

	DestroyLiveObjects();
	InvalidateQueries(ExecutionRecords, Handles, SchemaTypes, ChangedExternalQueries, bReuseResultChanged || bSchemaHashChanged);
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

		const FQueryRegistration* Registration = Record.Registration;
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
	DemandHandle(Handles.FindChecked(Target.Identity));

	AdvanceRecords();

	while (Executor.HasReadyQuery())
	{
		FQueryRunOutcome Outcome = Executor.RunNextQuery();

		if (Outcome.bFinished)
		{
			const FQueryIndex QueryIndex = Outcome.Query;
			FExecutionRecord& Record = ExecutionRecords[QueryIndex];
			const FQueryRegistration* Registration = Record.Registration;
			check(Registration != nullptr);

			Record.State = EQueryExecutionState::Completed;
			++Record.Registration->Counters.NumRun;

			if (Registration->GetValidation() == EQueryValidation::External && !Record.bListedAsExternal)
			{
				Record.bListedAsExternal = true;
				ExternalRecords.Add(&Record);
			}

			TArray<FHandleIndex> CreatedHandles;
			CreatedHandles.Reserve(Outcome.CreatedHandles.Num());
			for (const FQueryHash& Identity : Outcome.CreatedHandles)
			{
				CreatedHandles.Add(Handles.FindChecked(Identity));
			}

			OrphanHandles(Record.CreatedHandles, CreatedHandles);
			Record.CreatedHandles = MoveTemp(CreatedHandles);

			// A query that runs has no result: it was dropped when the query was invalidated, or when its check found a change
			check(Record.OpenerLinks.IsEmpty());

			FQueryResult& Result = Record.Result;
			Result = FQueryResult();
			Result.ReuseResult = Registration->GetReuseResult();

			// A query does not depend on what it made itself
			Outcome.OpenedHandles.RemoveAll([this, QueryIndex](const FOpenedHandle& Opened)
			{
				return Handles[Opened.Handle].ProducingQuery == QueryIndex;
			});

			const auto RecordSlot = [this, Registration](FHandleIndex OwnIndex, uint32 Index, const ANSICHAR* What, TArray<FHandleIndex>& OutForwards, TArray<FQueryHash>& OutContentHashes)
			{
				// The slot's own state: one that was forwarded may not have a value yet.
				const FHandleEntry& OwnHandle = Handles[OwnIndex];
				checkf(OwnHandle.State == EDataItemState::Finalized, TEXT("Query %hs returned without finalizing %hs %u, %s."), Registration->Name, What, Index, *LexToString(OwnHandle.Identity));

				OutForwards.Add(OwnHandle.ForwardedTo);
				OutContentHashes.Add(OwnHandle.ForwardedTo.IsValid() ? FQueryHash() : OwnHandle.ContentHash);
			};

			for (int32 Index = 0; Index < Record.CreatedHandles.Num(); ++Index)
			{
				const FHandleIndex OwnIndex = Record.CreatedHandles[Index];
				RecordSlot(OwnIndex, static_cast<uint32>(Index), "its handle", Result.HandleForwards, Result.HandleContentHashes);
				RecordSlot(FHandleTable::GetMetadataIndex(OwnIndex), static_cast<uint32>(Index), "the metadata of its handle", Result.MetadataForwards, Result.MetadataContentHashes);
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

void FQuerySession::CreateDataItem(const FQueryHash& Identity, const FQueryHash& ProducingQuery)
{
	const FQueryIndex ProducingIndex = ExecutionRecords.FindChecked(ProducingQuery);

	const FHandleIndex ExistingIndex = Handles.Find(Identity);
	if (ExistingIndex.IsValid())
	{
		// The query ran before and made this handle then. Invalidation cleared it, or a run that did not make it orphaned it.
		FHandleEntry& Existing = Handles[ExistingIndex];
		check(Existing.ProducingQuery == ProducingIndex && Existing.State != EDataItemState::Finalized);
		Existing.State = EDataItemState::Pending;
		Handles[FHandleTable::GetMetadataIndex(ExistingIndex)].State = EDataItemState::Pending;
		return;
	}

	Handles.Add(Identity, ProducingIndex);
}

FQueryCounters FQuerySession::GetQueryCounters() const
{
	FQueryCounters Total;
	for (const TPair<FQueryHash, TUniquePtr<FQueryRegistration>>& Registration : Registrations)
	{
		Total = Total + Registration.Value->Counters;
	}
	return Total;
}

TArray<FNamedQueryCounters> FQuerySession::GetQueryCountersByName() const
{
	TArray<FNamedQueryCounters> Queries;
	for (const TPair<FQueryHash, TUniquePtr<FQueryRegistration>>& Registration : Registrations)
	{
		const FQueryCounters& Counters = Registration.Value->Counters;
		if (Counters.NumRun != 0 || Counters.NumRevalidated != 0 || Counters.NumReusedFinished != 0 || Counters.NumReusedInProgress != 0)
		{
			Queries.Add(FNamedQueryCounters{Registration.Value->Name, Counters});
		}
	}

	Queries.Sort([](const FNamedQueryCounters& A, const FNamedQueryCounters& B)
	{
		return FCStringAnsi::Strcmp(A.Name, B.Name) < 0;
	});
	return Queries;
}

void FQuerySession::FinalizeDataItem(const FQueryHash& Identity, TArray64<uint8>&& Saved, const FDataItemType* Type)
{
	check(Type != nullptr);

	const FHandleIndex Index = Handles.FindChecked(Identity);
	FHandleEntry& Handle = GetPendingHandleEntry(Index);

	Handle.Type = Type;
	Handle.SchemaHash = Type->GetSchemaHash();
	SchemaHashes.Add(Type, Handle.SchemaHash);
	FinalizeWithContent(Handle, MoveTemp(Saved));
	CheckContentResaves(Handle, Identity);
	OnHandleBound(Index);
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
	const FHandleIndex Index = Handles.FindChecked(Identity);
	FHandleEntry& Handle = GetPendingHandleEntry(Index);

	FinalizeWithContent(Handle, MoveTemp(Bytes));
	OnHandleBound(Index);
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
	const FHandleIndex Index = Handles.FindChecked(Identity);
	FHandleEntry& Handle = GetPendingHandleEntry(Index);

	Handle.State = EDataItemState::Finalized;
	OnHandleBound(Index);
}

void FQuerySession::OnHandleBound(FHandleIndex Index)
{
	Executor.NotifyHandleBound(Index);

	FHandleEntry& Handle = Handles[Index];
	if (Handle.Waiting.IsEmpty())
	{
		return;
	}

	FHandleEntry& ResolvedHandle = GetForwardedHandleEntry(Handle);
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
	const FHandleIndex Index = Handles.FindChecked(Identity);
	FHandleEntry& Handle = GetPendingHandleEntry(Index);

	const FHandleIndex TargetIndex = Target.IsZero() ? FHandleIndex() : Handles.FindChecked(Target);
	for (FHandleIndex Link = TargetIndex; Link.IsValid(); Link = Handles[Link].ForwardedTo)
	{
		checkf(&Handles[Link] != &Handle, TEXT("Handle %ls was forwarded to itself, through %ls."), *LexToString(Identity), *LexToString(Target));
	}

	Handle.ForwardedTo = TargetIndex;
	Handle.State = EDataItemState::Finalized;

	// Those that asked for this handle did so before it had a forward.
	if (Handle.bDemanded)
	{
		DemandHandle(TargetIndex);
	}

	OnHandleBound(Index);
}

void FQuerySession::DemandDataItem(const FQueryHash& Identity)
{
	DemandHandle(Handles.FindChecked(Identity));
}

void FQuerySession::DemandDataItem(FHandleIndex Handle)
{
	DemandHandle(Handle);
}

FHandleIndex FQuerySession::GetDataItemForward(FHandleIndex Handle)
{
	return Handles[Handle].ForwardedTo;
}

FQueryHash FQuerySession::GetDataItemIdentity(FHandleIndex Handle)
{
	return Handles[Handle].Identity;
}

EDataItemState FQuerySession::GetDataItemState(const FQueryHash& Identity)
{
	return GetForwardedHandleEntry(Identity).State;
}

EDataItemState FQuerySession::GetDataItemState(FHandleIndex Handle)
{
	return GetForwardedHandleEntry(Handles[Handle]).State;
}

FQueryIndex FQuerySession::GetDataItemProducingQuery(FHandleIndex Handle)
{
	return Handles[Handle].ProducingQuery;
}

FQueryHash FQuerySession::GetDataItemProducingQuery(const FQueryHash& Identity)
{
	return ExecutionRecords[GetHandleEntry(Identity).ProducingQuery].Request.Identity;
}

FDataItemRead FQuerySession::ReadDataItem(const FQueryHash& Identity, const FDataItemType* ReaderType)
{
	FDataItemRead Read;
	Read.Handle = Handles.FindChecked(Identity);
	FHandleEntry& Handle = GetForwardedHandleEntry(Handles[Read.Handle], &Read.bForwarded);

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
	return Handles[Handles.FindChecked(Identity)];
}

FHandleEntry& FQuerySession::GetPendingHandleEntry(FHandleIndex Index)
{
	FHandleEntry& Handle = Handles[Index];
	checkf(Handle.State == EDataItemState::Pending, TEXT("Handle %ls was finalized twice."), *LexToString(Handle.Identity));
	return Handle;
}

void FQuerySession::OrphanHandles(const TArray<FHandleIndex>& OldHandles, const TArray<FHandleIndex>& NewHandles)
{
	if (OldHandles.IsEmpty())
	{
		return;
	}

	const TSet<FHandleIndex> Kept(NewHandles);
	for (const FHandleIndex OldIndex : OldHandles)
	{
		if (Kept.Contains(OldIndex))
		{
			continue;
		}

		for (const FHandleIndex Index : {OldIndex, FHandleTable::GetMetadataIndex(OldIndex)})
		{
			FHandleEntry& Handle = Handles[Index];
			check(Handle.State == EDataItemState::Pending && Handle.Object == nullptr);
			checkf(Handle.Waiting.IsEmpty(), TEXT("A query waits on handle %ls, which is orphaned: the query that made it ran again and did not make it."), *LexToString(Handle.Identity));
			Handle.State = EDataItemState::Orphaned;
			Handle.bDemanded = false;
		}
	}
}

FHandleEntry& FQuerySession::GetForwardedHandleEntry(const FQueryHash& Identity, bool* bOutForwarded)
{
	return GetForwardedHandleEntry(GetHandleEntry(Identity), bOutForwarded);
}

FHandleEntry& FQuerySession::GetForwardedHandleEntry(FHandleEntry& First, bool* bOutForwarded)
{
	if (bOutForwarded != nullptr)
	{
		*bOutForwarded = First.ForwardedTo.IsValid();
	}

	FHandleEntry* Handle = &First;
	while (true)
	{
		checkf(Handle->State != EDataItemState::Orphaned, TEXT("Handle %ls is orphaned: the query that made it ran again and did not make it."), *LexToString(Handle->Identity));
		if (!Handle->ForwardedTo.IsValid())
		{
			return *Handle;
		}
		Handle = &Handles[Handle->ForwardedTo];
	}
}

FHandleEntry& FQuerySession::GetFinalizedHandleEntry(const FQueryHash& Identity)
{
	FHandleEntry& Handle = GetForwardedHandleEntry(Identity);
	checkf(Handle.State == EDataItemState::Finalized, TEXT("Handle %ls was read before it was finalized."), *LexToString(Identity));
	return Handle;
}

FQueryMemoryStats FQuerySession::GetMemoryStats() const
{
	FQueryMemoryStats Stats;

	Stats.NumContents = static_cast<uint64>(Contents.Num());
	Stats.ContentBytes = Contents.GetAllocatedSize();
	for (const TPair<FQueryHash, TArray64<uint8>>& Content : Contents)
	{
		Stats.ContentBytes += Content.Value.GetAllocatedSize();
	}

	Stats.NumHandles = Handles.Num() - 1;
	Stats.HandleBytes = Handles.GetAllocatedSize();
	for (uint32 Value = 1; Value < Handles.Num(); ++Value)
	{
		if (Handles[FHandleIndex{Value}].Object != nullptr)
		{
			++Stats.NumLiveObjects;
		}
	}

	ExecutionRecords.AddMemoryStats(Stats);
	return Stats;
}

FQueryHash FQuerySession::FindOrAddQuery(FQueryRegistration& Registration, FQueryRequest&& Query)
{
	const FQueryIndex ExistingIndex = ExecutionRecords.Find(Query.Identity);
	if (ExistingIndex.IsValid())
	{
		const FExecutionRecord& Existing = ExecutionRecords[ExistingIndex];
		switch (Existing.State)
		{
		case EQueryExecutionState::Stale:
		case EQueryExecutionState::Suspect:
			break;
		case EQueryExecutionState::Completed:
			++Registration.Counters.NumReusedFinished;
			break;
		case EQueryExecutionState::Requested:
		case EQueryExecutionState::Queued:
		case EQueryExecutionState::Checking:
		case EQueryExecutionState::Executing:
			++Registration.Counters.NumReusedInProgress;
			break;
		case EQueryExecutionState::NotRequested:
			checkNoEntry();
			break;
		}
		return Handles[Existing.OutputHandle].Identity;
	}

	const FQueryHash OutputIdentity = MakeHandleIdentity(Query.Identity, 0);
	const FQueryIndex QueryIndex = ExecutionRecords.Add(MoveTemp(Query));

	FExecutionRecord& Record = ExecutionRecords[QueryIndex];
	Record.Registration = &Registration;
	Record.OutputHandle = Handles.Add(OutputIdentity, QueryIndex);

	TArray<FQueryHash>& InputIdentities = Record.Request.InputHandleDependencies;
	Record.InputHandles.Reserve(InputIdentities.Num());
	for (const FQueryHash& InputIdentity : InputIdentities)
	{
		Record.InputHandles.Add(Handles.FindChecked(InputIdentity));
	}
	InputIdentities.Empty();

	return OutputIdentity;
}

void FQuerySession::DemandQuery(FQueryIndex QueryIndex)
{
	FExecutionRecord& Record = ExecutionRecords[QueryIndex];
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

	for (const FHandleIndex Input : Record.InputHandles)
	{
		DemandHandle(Input);
	}
}

void FQuerySession::DemandHandle(FHandleIndex Index)
{
	FHandleIndex NextLink;
	for (FHandleIndex Link = Index; Link.IsValid(); Link = NextLink)
	{
		FHandleEntry& Handle = Handles[Link];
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
	const TArray<FHandleIndex>& Inputs = Record.InputHandles;
	for (; Record.NextDependencyIndex < Inputs.Num(); ++Record.NextDependencyIndex)
	{
		FHandleEntry& Handle = GetForwardedHandleEntry(Handles[Inputs[Record.NextDependencyIndex]]);
		if (Handle.State != EDataItemState::Finalized)
		{
			Handle.Waiting.Add(Record);
			return;
		}
	}

	const FQueryRegistration* Registration = Record.Registration;
	check(Registration != nullptr);

	Record.State = EQueryExecutionState::Executing;
	--NumQueued;
	Executor.Start(Record, *Registration);
}

void FQuerySession::AdvanceSuspectCheck(FExecutionRecord& Record)
{
	const FQueryResult& Result = Record.Result;

	bool bChanged = false;
	for (; Record.NextDependencyIndex < Result.OpenedHandles.Num() && !bChanged; ++Record.NextDependencyIndex)
	{
		const FOpenedHandle& Opened = Result.OpenedHandles[Record.NextDependencyIndex];

		// Requesting the handle can queue other queries, and other checks
		DemandHandle(Opened.Handle);

		FHandleEntry& Handle = GetForwardedHandleEntry(Handles[Opened.Handle]);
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
	const auto BindSlot = [this](FHandleIndex Index, const FQueryHash& ContentHash, FHandleIndex ForwardedTo)
	{
		FHandleEntry& Handle = Handles[Index];
		check(Handle.State == EDataItemState::Pending);

		Handle.ContentHash = ContentHash;
		Handle.ForwardedTo = ForwardedTo;
		Handle.State = EDataItemState::Finalized;

		// Those that asked for this handle did so before it had a forward.
		if (Handle.bDemanded)
		{
			DemandHandle(ForwardedTo);
		}

		OnHandleBound(Index);
	};

	for (int32 HandleIndex = 0; HandleIndex < Record.CreatedHandles.Num(); ++HandleIndex)
	{
		const FHandleIndex Index = Record.CreatedHandles[HandleIndex];
		BindSlot(Index, Result.HandleContentHashes[HandleIndex], Result.HandleForwards[HandleIndex]);
		BindSlot(FHandleTable::GetMetadataIndex(Index), Result.MetadataContentHashes[HandleIndex], Result.MetadataForwards[HandleIndex]);
	}

	Record.State = EQueryExecutionState::Completed;
	++Record.Registration->Counters.NumRevalidated;
}
