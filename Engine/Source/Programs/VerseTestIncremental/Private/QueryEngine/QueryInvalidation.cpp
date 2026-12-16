// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QueryInvalidation.h"

#include "QueryEngine/QueryHandle.h"
#include "QueryEngine/QueryHandleIdentity.h"
#include "QueryEngine/QueryRegistry.h"
#include "QueryEngine/QuerySession.h"
#include "QueryEngine/QuerySessionImpl.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"

// Calls Visit with the identity of each slot the query produced: its handles, and the metadata of each.
template <typename TVisit>
static void ForEachProducedSlot(const FExecutionRecord& Record, TVisit&& Visit)
{
	for (const FIoHash& Identity : Record.CreatedHandles)
	{
		Visit(Identity);
		Visit(MakeMetadataIdentity(Identity));
	}
}

static void ClearHandles(const FExecutionRecord& Record, TMap<FIoHash, FHandleEntry>& Handles)
{
	ForEachProducedSlot(Record, [&Handles](const FIoHash& Identity)
	{
		FHandleEntry& Handle = Handles.FindChecked(Identity);
		check(Handle.Object == nullptr);
		Handle.State = EDataItemState::Pending;
		Handle.bDemanded = false;
		Handle.ContentHash = FIoHash();
		Handle.ForwardedTo = FIoHash();
	});
}

// True if every type the query opened a handle as still has the schema hash the query recorded.
static bool AreOpenedSchemasCurrent(const FExecutionRecord& Record, const TMap<FString, FIoHash>& SchemaHashes)
{
	for (const FOpenedSchema& Opened : Record.Result.OpenedSchemas)
	{
		const FIoHash* Current = SchemaHashes.Find(Opened.TypeName);
		if (Current == nullptr || *Current != Opened.Hash)
		{
			return false;
		}
	}
	return true;
}

// True if every typed value the query produced was saved with the schema hash its type has now.
static bool AreProducedSchemasCurrent(const FExecutionRecord& Record, const TMap<FIoHash, FHandleEntry>& Handles)
{
	bool bCurrent = true;
	ForEachProducedSlot(Record, [&Handles, &bCurrent](const FIoHash& Identity)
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
static bool IsReuseResultCurrent(const FExecutionRecord& Record, const TMap<FIoHash, TUniquePtr<FQueryRegistration>>& Registrations)
{
	const TUniquePtr<FQueryRegistration>* Registration = Registrations.Find(Record.Request.BaseIdentity);
	return Registration != nullptr && (*Registration)->GetReuseResult() == Record.Result.ReuseResult;
}

void InvalidateQueries(TMap<FIoHash, TUniquePtr<FExecutionRecord>>& ExecutionRecords, TMap<FIoHash, FHandleEntry>& Handles, const TMap<FString, const FDataItemType*>& SchemaTypes, const TMap<FIoHash, TUniquePtr<FQueryRegistration>>& Registrations, const TSet<FIoHash>& ChangedExternalQueries)
{
	// Ness type name to its schema hash now
	TMap<FString, FIoHash> SchemaHashes;
	for (const TPair<FString, const FDataItemType*>& SchemaType : SchemaTypes)
	{
		SchemaHashes.Add(SchemaType.Key, SchemaType.Value->GetSchemaHash());
	}

	// Handle identity to the completed queries that opened it
	TMap<FIoHash, TArray<FExecutionRecord*>> Openers;

	// Invalidated queries whose openers are still to be marked
	TArray<FExecutionRecord*> ToSpread;

	for (const TPair<FIoHash, TUniquePtr<FExecutionRecord>>& Pair : ExecutionRecords)
	{
		FExecutionRecord& Record = *Pair.Value;

		// A query left stale or suspect by an earlier build is already cleared, and so is everything that opened it.
		if (Record.State != EQueryExecutionState::Completed)
		{
			// A suspect one kept its result, which must not be reused either.
			if (Record.State == EQueryExecutionState::Suspect && !IsReuseResultCurrent(Record, Registrations))
			{
				Record.State = EQueryExecutionState::Stale;
				Record.Result = FQueryResult();
			}
			continue;
		}

		for (const FOpenedHandle& Opened : Record.Result.OpenedHandles)
		{
			Openers.FindOrAdd(Opened.Identity).Add(&Record);
		}

		if (ChangedExternalQueries.Contains(Record.Request.Identity)
			|| !IsReuseResultCurrent(Record, Registrations)
			|| !AreOpenedSchemasCurrent(Record, SchemaHashes)
			|| !AreProducedSchemasCurrent(Record, Handles))
		{
			Record.State = EQueryExecutionState::Stale;
			ToSpread.Add(&Record);
		}
	}

	while (!ToSpread.IsEmpty())
	{
		FExecutionRecord& Record = *ToSpread.Pop();

		ForEachProducedSlot(Record, [&Openers, &ToSpread](const FIoHash& Identity)
		{
			const TArray<FExecutionRecord*>* HandleOpeners = Openers.Find(Identity);
			if (HandleOpeners == nullptr)
			{
				return;
			}

			for (FExecutionRecord* Opener : *HandleOpeners)
			{
				if (Opener->State == EQueryExecutionState::Completed)
				{
					Opener->State = EQueryExecutionState::Suspect;
					ToSpread.Add(Opener);
				}
			}
		});

		ClearHandles(Record, Handles);

		// Only a suspect query keeps its result, to compare against.
		if (Record.State == EQueryExecutionState::Stale)
		{
			Record.Result = FQueryResult();
		}
	}
}
