// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QueryOpenedTable.h"

#include "QueryEngine/QueryHandleTable.h"
#include "QueryEngine/QuerySession.h"

#include "Misc/AssertionMacros.h"

static_assert(sizeof(FOpenedEntry) == 16);

// The handle entry that points to the first of those that opened the handle
static FHandleEntry& GetOpenedListEntry(FHandleTable& Handles, FHandleIndex Index)
{
	FHandleEntry* Entry = Handles.FindEntry(Index);
	return Entry != nullptr ? *Entry : Handles[Index.GetHandle()];
}

FOpenedHandleTable::FOpenedHandleTable()
{
	// The index that is not valid
	Entries.Add();
}

FOpenedIndex FOpenedHandleTable::Add(FQueryIndex Opener, TConstArrayView<FOpenedHandle> Opened, FHandleTable& Handles)
{
	const uint32 Num = static_cast<uint32>(Opened.Num());
	if (Num == 0)
	{
		return FOpenedIndex();
	}

	FOpenedIndex First;
	TArray<FOpenedIndex>* Removed = RemovedRuns.Find(Num);
	if (Removed != nullptr && !Removed->IsEmpty())
	{
		First = Removed->Pop();
	}
	else
	{
		First.Value = static_cast<uint32>(Entries.Add(Opened.Num()));
	}

	for (uint32 Offset = 0; Offset < Num; ++Offset)
	{
		const FOpenedHandle& Source = Opened[static_cast<int32>(Offset)];
		const FOpenedIndex Index{First.Value + Offset};
		FHandleEntry& Handle = GetOpenedListEntry(Handles, Source.Handle.GetIndex());

		FOpenedEntry& Entry = Entries[static_cast<int32>(Index.Value)];
		Entry.Handle = Source.Handle;
		Entry.Opener = Opener;
		Entry.Previous = FOpenedIndex();
		Entry.Next = Handle.FirstOpener;
		if (Entry.Next.IsValid())
		{
			Entries[static_cast<int32>(Entry.Next.Value)].Previous = Index;
		}
		Handle.FirstOpener = Index;
	}
	return First;
}

void FOpenedHandleTable::Remove(FOpenedIndex First, uint32 Num, FHandleTable& Handles)
{
	if (Num == 0)
	{
		return;
	}

	for (uint32 Offset = 0; Offset < Num; ++Offset)
	{
		const FOpenedEntry& Entry = Entries[static_cast<int32>(First.Value + Offset)];
		if (Entry.Previous.IsValid())
		{
			Entries[static_cast<int32>(Entry.Previous.Value)].Next = Entry.Next;
		}
		else
		{
			GetOpenedListEntry(Handles, Entry.Handle.GetIndex()).FirstOpener = Entry.Next;
		}

		if (Entry.Next.IsValid())
		{
			Entries[static_cast<int32>(Entry.Next.Value)].Previous = Entry.Previous;
		}
	}

	RemovedRuns.FindOrAdd(Num).Add(First);
}

void FOpenedHandleTable::MoveToMetadataEntry(FHandleIndex MetadataIndex, FHandleTable& Handles)
{
	FHandleEntry& Handle = Handles[MetadataIndex.GetHandle()];
	FHandleEntry& Metadata = Handles[MetadataIndex];
	check(!Metadata.FirstOpener.IsValid());

	FOpenedIndex Next;
	for (FOpenedIndex Index = Handle.FirstOpener; Index.IsValid(); Index = Next)
	{
		FOpenedEntry& Entry = Entries[static_cast<int32>(Index.Value)];
		Next = Entry.Next;
		if (Entry.Handle.GetIndex() != MetadataIndex)
		{
			continue;
		}

		if (Entry.Previous.IsValid())
		{
			Entries[static_cast<int32>(Entry.Previous.Value)].Next = Entry.Next;
		}
		else
		{
			Handle.FirstOpener = Entry.Next;
		}
		if (Entry.Next.IsValid())
		{
			Entries[static_cast<int32>(Entry.Next.Value)].Previous = Entry.Previous;
		}

		Entry.Previous = FOpenedIndex();
		Entry.Next = Metadata.FirstOpener;
		if (Entry.Next.IsValid())
		{
			Entries[static_cast<int32>(Entry.Next.Value)].Previous = Index;
		}
		Metadata.FirstOpener = Index;
	}
}

uint64 FOpenedHandleTable::GetAllocatedSize() const
{
	uint64 Size = static_cast<uint64>(Entries.Num()) * sizeof(FOpenedEntry) + RemovedRuns.GetAllocatedSize();
	for (const TPair<uint32, TArray<FOpenedIndex>>& Removed : RemovedRuns)
	{
		Size += Removed.Value.GetAllocatedSize();
	}
	return Size;
}
