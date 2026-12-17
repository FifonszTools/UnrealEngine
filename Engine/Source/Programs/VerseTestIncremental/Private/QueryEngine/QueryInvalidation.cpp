// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QueryInvalidation.h"

#include "QueryEngine/QueryHandle.h"
#include "QueryEngine/QueryHandleIdentity.h"
#include "QueryEngine/QueryRegistry.h"
#include "QueryEngine/QuerySession.h"
#include "QueryEngine/QuerySessionImpl.h"

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AssertionMacros.h"

static TAutoConsoleVariable<bool> CVarPedanticInvalidation(
	TEXT("VerseIncremental.PedanticInvalidation"),
	true,
	TEXT("At the start of a build, also work out the state of each query from every query and the handles its result says it opened, and assert that the stale check leaves each in that state."));

// Calls Visit with the identity of each slot the query produced: its handles, and the metadata of each.
template <typename TVisit>
static void ForEachProducedSlot(const FExecutionRecord& Record, TVisit&& Visit)
{
	for (const FQueryHash& Identity : Record.CreatedHandles)
	{
		Visit(Identity);
		Visit(MakeMetadataIdentity(Identity));
	}
}

static void ClearHandles(const FExecutionRecord& Record, TMap<FQueryHash, FHandleEntry>& Handles)
{
	ForEachProducedSlot(Record, [&Handles](const FQueryHash& Identity)
	{
		FHandleEntry& Handle = Handles.FindChecked(Identity);
		check(Handle.Object == nullptr);
		Handle.State = EDataItemState::Pending;
		Handle.bDemanded = false;
		Handle.ContentHash = FQueryHash();
		Handle.ForwardedTo = FQueryHash();
	});
}

// True if every type the query opened a handle as still has the schema hash the query recorded.
static bool AreOpenedSchemasCurrent(const FExecutionRecord& Record, const TMap<FString, FQueryHash>& SchemaHashes)
{
	for (const FOpenedSchema& Opened : Record.Result.OpenedSchemas)
	{
		const FQueryHash* Current = SchemaHashes.Find(Opened.TypeName);
		if (Current == nullptr || *Current != Opened.Hash)
		{
			return false;
		}
	}
	return true;
}

// True if every typed value the query produced was saved with the schema hash its type has now.
static bool AreProducedSchemasCurrent(const FExecutionRecord& Record, const TMap<FQueryHash, FHandleEntry>& Handles)
{
	bool bCurrent = true;
	ForEachProducedSlot(Record, [&Handles, &bCurrent](const FQueryHash& Identity)
	{
		const FHandleEntry& Handle = Handles.FindChecked(Identity);
		if (Handle.Type != nullptr && !Handle.ContentHash.IsZero() && Handle.SchemaHash != Handle.Type->GetSchemaHash())
		{
			bCurrent = false;
		}
	});
	return bCurrent;
}

// True if the query's registration has the ReuseResult the result was stamped with.
static bool IsReuseResultCurrent(const FExecutionRecord& Record, const TMap<FQueryHash, TUniquePtr<FQueryRegistration>>& Registrations)
{
	const TUniquePtr<FQueryRegistration>* Registration = Registrations.Find(Record.Request.BaseIdentity);
	return Registration != nullptr && (*Registration)->GetReuseResult() == Record.Result.ReuseResult;
}

// Ness type name to its schema hash now
static TMap<FString, FQueryHash> GetSchemaHashes(const TMap<FString, const FDataItemType*>& SchemaTypes)
{
	TMap<FString, FQueryHash> SchemaHashes;
	for (const TPair<FString, const FDataItemType*>& SchemaType : SchemaTypes)
	{
		SchemaHashes.Add(SchemaType.Key, SchemaType.Value->GetSchemaHash());
	}
	return SchemaHashes;
}

// True if the completed query's result was made with a ReuseResult or a schema hash that is not the one now
static bool IsResultOutOfDate(const FExecutionRecord& Record, const TMap<FQueryHash, FHandleEntry>& Handles, const TMap<FString, FQueryHash>& SchemaHashes, const TMap<FQueryHash, TUniquePtr<FQueryRegistration>>& Registrations)
{
	return !IsReuseResultCurrent(Record, Registrations)
		|| !AreOpenedSchemasCurrent(Record, SchemaHashes)
		|| !AreProducedSchemasCurrent(Record, Handles);
}

void LinkOpenedHandles(FExecutionRecord& Record, TMap<FQueryHash, FHandleEntry>& Handles)
{
	check(Record.OpenerLinks.IsEmpty());

	const TArray<FOpenedHandle>& OpenedHandles = Record.Result.OpenedHandles;
	Record.OpenerLinks.SetNum(OpenedHandles.Num());
	for (int32 Index = 0; Index < OpenedHandles.Num(); ++Index)
	{
		FHandleEntry& Handle = Handles.FindChecked(OpenedHandles[Index].Identity);

		FOpenerLink& Link = Record.OpenerLinks[Index];
		Link.Opener = &Record;
		Link.Next = Handle.FirstOpener;
		if (Link.Next != nullptr)
		{
			Link.Next->Previous = &Link;
		}
		Handle.FirstOpener = &Link;
	}
}

void DropQueryResult(FExecutionRecord& Record, TMap<FQueryHash, FHandleEntry>& Handles)
{
	for (int32 Index = 0; Index < Record.OpenerLinks.Num(); ++Index)
	{
		const FOpenerLink& Link = Record.OpenerLinks[Index];
		if (Link.Previous != nullptr)
		{
			Link.Previous->Next = Link.Next;
		}
		else
		{
			Handles.FindChecked(Record.Result.OpenedHandles[Index].Identity).FirstOpener = Link.Next;
		}

		if (Link.Next != nullptr)
		{
			Link.Next->Previous = Link.Previous;
		}
	}

	Record.OpenerLinks.Empty();
	Record.Result = FQueryResult();
}

// The state the stale check has to leave each query in, from every query and the handles its result says it opened.
// Changes nothing.
static TMap<const FExecutionRecord*, EQueryExecutionState> FindStatesFromEveryQuery(const TMap<FQueryHash, TUniquePtr<FExecutionRecord>>& ExecutionRecords, const TMap<FQueryHash, FHandleEntry>& Handles, const TMap<FString, const FDataItemType*>& SchemaTypes, const TMap<FQueryHash, TUniquePtr<FQueryRegistration>>& Registrations, TConstArrayView<FQueryHash> ChangedExternalQueries)
{
	const TMap<FString, FQueryHash> SchemaHashes = GetSchemaHashes(SchemaTypes);
	const TSet<FQueryHash> ChangedExternal(ChangedExternalQueries);

	TMap<const FExecutionRecord*, EQueryExecutionState> States;

	// Handle identity to the completed queries that opened it
	TMap<FQueryHash, TArray<const FExecutionRecord*>> Openers;

	TArray<const FExecutionRecord*> ToSpread;

	for (const TPair<FQueryHash, TUniquePtr<FExecutionRecord>>& Pair : ExecutionRecords)
	{
		const FExecutionRecord& Record = *Pair.Value;
		EQueryExecutionState& State = States.Add(&Record, Record.State);

		if (Record.State != EQueryExecutionState::Completed)
		{
			if (Record.State == EQueryExecutionState::Suspect && !IsReuseResultCurrent(Record, Registrations))
			{
				State = EQueryExecutionState::Stale;
			}
			continue;
		}

		for (const FOpenedHandle& Opened : Record.Result.OpenedHandles)
		{
			Openers.FindOrAdd(Opened.Identity).Add(&Record);
		}

		if (ChangedExternal.Contains(Record.Request.Identity) || IsResultOutOfDate(Record, Handles, SchemaHashes, Registrations))
		{
			State = EQueryExecutionState::Stale;
			ToSpread.Add(&Record);
		}
	}

	while (!ToSpread.IsEmpty())
	{
		ForEachProducedSlot(*ToSpread.Pop(), [&Openers, &States, &ToSpread](const FQueryHash& Identity)
		{
			const TArray<const FExecutionRecord*>* HandleOpeners = Openers.Find(Identity);
			if (HandleOpeners == nullptr)
			{
				return;
			}

			for (const FExecutionRecord* Opener : *HandleOpeners)
			{
				EQueryExecutionState& State = States.FindChecked(Opener);
				if (State == EQueryExecutionState::Completed)
				{
					State = EQueryExecutionState::Suspect;
					ToSpread.Add(Opener);
				}
			}
		});
	}
	return States;
}

void InvalidateQueries(TMap<FQueryHash, TUniquePtr<FExecutionRecord>>& ExecutionRecords, TMap<FQueryHash, FHandleEntry>& Handles, const TMap<FString, const FDataItemType*>& SchemaTypes, const TMap<FQueryHash, TUniquePtr<FQueryRegistration>>& Registrations, TConstArrayView<FQueryHash> ChangedExternalQueries, bool bCheckEveryQuery)
{
	const bool bPedantic = CVarPedanticInvalidation.GetValueOnAnyThread();

	TMap<const FExecutionRecord*, EQueryExecutionState> ExpectedStates;
	if (bPedantic)
	{
		ExpectedStates = FindStatesFromEveryQuery(ExecutionRecords, Handles, SchemaTypes, Registrations, ChangedExternalQueries);
	}

	// Invalidated queries whose openers are still to be marked
	TArray<FExecutionRecord*> ToSpread;

	for (const FQueryHash& Identity : ChangedExternalQueries)
	{
		// A query left stale or suspect by an earlier build is already cleared, and so is everything that opened it.
		const TUniquePtr<FExecutionRecord>* Record = ExecutionRecords.Find(Identity);
		if (Record != nullptr && (*Record)->State == EQueryExecutionState::Completed)
		{
			(*Record)->State = EQueryExecutionState::Stale;
			ToSpread.Add(Record->Get());
		}
	}

	if (bCheckEveryQuery)
	{
		const TMap<FString, FQueryHash> SchemaHashes = GetSchemaHashes(SchemaTypes);

		for (const TPair<FQueryHash, TUniquePtr<FExecutionRecord>>& Pair : ExecutionRecords)
		{
			FExecutionRecord& Record = *Pair.Value;

			if (Record.State == EQueryExecutionState::Completed)
			{
				if (IsResultOutOfDate(Record, Handles, SchemaHashes, Registrations))
				{
					Record.State = EQueryExecutionState::Stale;
					ToSpread.Add(&Record);
				}
			}
			else if (Record.State == EQueryExecutionState::Suspect && !IsReuseResultCurrent(Record, Registrations))
			{
				// A suspect one kept its result, which must not be reused either.
				Record.State = EQueryExecutionState::Stale;
				DropQueryResult(Record, Handles);
			}
		}
	}

	while (!ToSpread.IsEmpty())
	{
		FExecutionRecord& Record = *ToSpread.Pop();

		ForEachProducedSlot(Record, [&Handles, &ToSpread](const FQueryHash& Identity)
		{
			for (const FOpenerLink* Link = Handles.FindChecked(Identity).FirstOpener; Link != nullptr; Link = Link->Next)
			{
				if (Link->Opener->State == EQueryExecutionState::Completed)
				{
					Link->Opener->State = EQueryExecutionState::Suspect;
					ToSpread.Add(Link->Opener);
				}
			}
		});

		ClearHandles(Record, Handles);

		// Only a suspect query keeps its result, to compare against.
		if (Record.State == EQueryExecutionState::Stale)
		{
			DropQueryResult(Record, Handles);
		}
	}

	if (bPedantic)
	{
		for (const TPair<const FExecutionRecord*, EQueryExecutionState>& Expected : ExpectedStates)
		{
			checkf(Expected.Key->State == Expected.Value, TEXT("The stale check left query %ls in state %d. A check of every query gives state %d."),
				*LexToString(Expected.Key->Request.Identity), static_cast<int32>(Expected.Key->State), static_cast<int32>(Expected.Value));
		}
	}
}
