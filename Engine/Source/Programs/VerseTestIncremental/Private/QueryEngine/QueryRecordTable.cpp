// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QueryRecordTable.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

FQueryRecordTable::FQueryRecordTable()
{
	// Value zero is no query
	Records.Add();
}

FQueryIndex FQueryRecordTable::Find(const FQueryHash& QueryIdentity) const
{
	const FQueryIndex* Index = Indices.Find(QueryIdentity);
	return Index != nullptr ? *Index : FQueryIndex();
}

FQueryIndex FQueryRecordTable::FindChecked(const FQueryHash& QueryIdentity) const
{
	const FQueryIndex Index = Find(QueryIdentity);
	checkf(Index.IsValid(), TEXT("Query %s has no execution record."), *LexToString(QueryIdentity));
	return Index;
}

void FQueryRecordTable::AddMemoryStats(FQueryMemoryStats& Stats) const
{
	Stats.NumRecords += static_cast<uint64>(Records.Num()) - 1;
	Stats.RecordBytes += static_cast<uint64>(Records.Num()) * sizeof(FExecutionRecord) + Indices.GetAllocatedSize();

	for (int32 Index = 1; Index < Records.Num(); ++Index)
	{
		const FExecutionRecord& Record = Records[Index];
		const FQueryResult& Result = Record.Result;

		Stats.RecordArgumentBytes += Record.Request.Arguments.GetAllocatedSize() + Record.Request.InputHandleDependencies.GetAllocatedSize() + Record.InputHandles.GetAllocatedSize();
		Stats.RecordOpenedBytes += Result.OpenedHandles.GetAllocatedSize() + Record.OpenerLinks.GetAllocatedSize();

		Stats.RecordSchemaBytes += Result.OpenedSchemas.GetAllocatedSize();
		for (const FOpenedSchema& Opened : Result.OpenedSchemas)
		{
			Stats.RecordSchemaBytes += Opened.TypeName.GetAllocatedSize();
		}

		Stats.RecordCreatedBytes += Record.CreatedHandles.GetAllocatedSize();
		Stats.RecordCreatedBytes += Result.HandleContentHashes.GetAllocatedSize() + Result.HandleForwards.GetAllocatedSize();
		Stats.RecordCreatedBytes += Result.MetadataContentHashes.GetAllocatedSize() + Result.MetadataForwards.GetAllocatedSize();
	}
}

FQueryIndex FQueryRecordTable::Add(FQueryRequest&& Request)
{
	check(!Request.Identity.IsZero() && !Indices.Contains(Request.Identity));

	const FQueryIndex Index{static_cast<uint32>(Records.Add())};
	Indices.Add(Request.Identity, Index);
	FExecutionRecord& Record = (*this)[Index];
	Record.Index = Index;
	Record.Request = MoveTemp(Request);
	return Index;
}
