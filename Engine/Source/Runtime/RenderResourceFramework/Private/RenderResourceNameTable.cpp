// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderResourceNameTable.h"

#if WITH_EDITOR

#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "HAL/CriticalSection.h"
#include "Misc/Optional.h"
#include "Misc/ScopeLock.h"
#include "RenderResourceFrameworkPrivate.h"
#include "RenderResourceHandlePrivate.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace UE::RenderResource::Private
{
	using namespace UE::DerivedData;

	struct FNameTableEntry
	{
		FBuildKey DdcKey = FBuildKey::Empty;
		FOptionalBuildDefinition Definition;
		TOptional<FNameLocation> Location;
		/** Compared only, so a publisher in BeginDestroy still withdraws its entry. */
		const UObject* Publisher = nullptr;
		TWeakObjectPtr<UObject> WeakPublisher;
		/** The publisher's full object path, which tells a sub-id collision from a reloaded or replaced object. */
		FString SourcePath;
	};

	struct FNameTable
	{
		FCriticalSection Lock;
		TMap<FIoChunkId, FNameTableEntry> Entries;
		uint64 NextPublishSerial = 1;
	};

	/** Never destroyed: payload source callbacks may read it during engine exit. */
	static FNameTable& GetNameTable()
	{
		static FNameTable* Table = new FNameTable();
		return *Table;
	}

	/** The refusal rule of PublishName: a live publisher of another source path owns the entry. Logs the collision when it does. */
	static bool IsRefused(const FNameTableEntry& Entry, const FRenderResourceHandle& Name, const UObject* Publisher, FStringView SourcePath)
	{
		if (Entry.Publisher == Publisher || !Entry.WeakPublisher.IsValid() || FStringView(Entry.SourcePath).Equals(SourcePath, ESearchCase::IgnoreCase))
		{
			return false;
		}
		UE_LOGF(LogRenderResourceFramework, Error, "Render resource handle %ls of '%.*ls' already belongs to '%ls': the path-derived sub-ids collide, and one of the two objects has to be renamed.",
			*LexToString(Name), SourcePath.Len(), SourcePath.GetData(), *Entry.SourcePath);
		return true;
	}

	bool CanTakeName(const FRenderResourceHandle& Name, const UObject* Object, FStringView SourcePath)
	{
		check(IsInGameThread());
		FNameTable& Table = GetNameTable();
		FScopeLock ScopeLock(&Table.Lock);
		const FNameTableEntry* Entry = Table.Entries.Find(GetChunkId(Name));
		return Entry == nullptr || !IsRefused(*Entry, Name, Object, SourcePath);
	}

	bool ClaimName(const FRenderResourceHandle& Name, UObject* Publisher, FStringView SourcePath)
	{
		check(IsInGameThread());
		FNameTable& Table = GetNameTable();
		FScopeLock ScopeLock(&Table.Lock);
		const FIoChunkId& ChunkId = GetChunkId(Name);
		FNameTableEntry* Entry = Table.Entries.Find(ChunkId);
		if (Entry == nullptr)
		{
			Entry = &Table.Entries.Add(ChunkId);
		}
		else if (IsRefused(*Entry, Name, Publisher, SourcePath))
		{
			return false;
		}
		Entry->Publisher = Publisher;
		Entry->WeakPublisher = Publisher;
		Entry->SourcePath = FString(SourcePath);
		return true;
	}

	EPublishResult PublishName(const FRenderResourceHandle& Name, const FOptionalBuildDefinition& Definition, UObject* Publisher, FStringView SourcePath)
	{
		check(IsInGameThread());
		const FBuildKey DdcKey = Definition ? Definition.Get().GetKey() : FBuildKey::Empty;
		FNameTable& Table = GetNameTable();
		FScopeLock ScopeLock(&Table.Lock);
		FNameTableEntry* Entry = Table.Entries.Find(GetChunkId(Name));
		if (Entry == nullptr)
		{
			Entry = &Table.Entries.Add(GetChunkId(Name));
			Entry->DdcKey = DdcKey;
			Entry->Definition = Definition;
			Entry->Publisher = Publisher;
			Entry->WeakPublisher = Publisher;
			Entry->SourcePath = FString(SourcePath);
			return EPublishResult::KeyChanged;
		}
		if (IsRefused(*Entry, Name, Publisher, SourcePath))
		{
			return EPublishResult::Refused;
		}
		Entry->Publisher = Publisher;
		Entry->WeakPublisher = Publisher;
		Entry->SourcePath = FString(SourcePath);
		if (Entry->DdcKey == DdcKey && Entry->Definition.IsValid() == Definition.IsValid())
		{
			return EPublishResult::Unchanged;
		}
		// The location stays for the poison that follows, which clears it and notifies the renderer.
		Entry->DdcKey = DdcKey;
		Entry->Definition = Definition;
		return EPublishResult::KeyChanged;
	}

	bool WithdrawName(const FRenderResourceHandle& Name, const UObject* Publisher)
	{
		check(IsInGameThread());
		FNameTable& Table = GetNameTable();
		FScopeLock ScopeLock(&Table.Lock);
		const FNameTableEntry* Entry = Table.Entries.Find(GetChunkId(Name));
		if (Entry == nullptr || Entry->Publisher != Publisher)
		{
			return false;
		}
		const bool bHadLocation = Entry->Location.IsSet();
		Table.Entries.Remove(GetChunkId(Name));
		return bHadLocation;
	}

	void ClearLocations(TConstArrayView<FRenderResourceHandle> Names, TArray<FRenderResourceHandle>& OutCleared)
	{
		check(IsInGameThread());
		FNameTable& Table = GetNameTable();
		FScopeLock ScopeLock(&Table.Lock);
		for (const FRenderResourceHandle& Name : Names)
		{
			FNameTableEntry* Entry = Table.Entries.Find(GetChunkId(Name));
			if (Entry != nullptr && Entry->Location.IsSet())
			{
				Entry->Location.Reset();
				OutCleared.Add(Name);
			}
		}
	}

	bool SetLocation(const FRenderResourceHandle& Name, const FBuildKey& DdcKey, const FNameLocation& Location, bool& bOutChanged)
	{
		check(IsInGameThread());
		bOutChanged = false;
		FNameTable& Table = GetNameTable();
		FScopeLock ScopeLock(&Table.Lock);
		FNameTableEntry* Entry = Table.Entries.Find(GetChunkId(Name));
		if (Entry == nullptr || Entry->DdcKey != DdcKey)
		{
			return false;
		}
		bOutChanged = !Entry->Location.IsSet() || !Entry->Location.GetValue().HasSamePayload(Location);
		if (bOutChanged)
		{
			FNameLocation Published = Location;
			Published.PublishSerial = Table.NextPublishSerial++;
			Entry->Location = Published;
		}
		return true;
	}

	bool FindDdcKey(const FRenderResourceHandle& Name, FBuildKey& OutDdcKey)
	{
		FNameTable& Table = GetNameTable();
		FScopeLock ScopeLock(&Table.Lock);
		const FNameTableEntry* Entry = Table.Entries.Find(GetChunkId(Name));
		if (Entry == nullptr || !Entry->Definition)
		{
			return false;
		}
		OutDdcKey = Entry->DdcKey;
		return true;
	}

	bool FindLocation(const FRenderResourceHandle& Name, FNameLocation& OutLocation)
	{
		FNameTable& Table = GetNameTable();
		FScopeLock ScopeLock(&Table.Lock);
		const FNameTableEntry* Entry = Table.Entries.Find(GetChunkId(Name));
		if (Entry == nullptr || !Entry->Location.IsSet())
		{
			return false;
		}
		OutLocation = Entry->Location.GetValue();
		return true;
	}

	bool HasEntry(const FRenderResourceHandle& Name)
	{
		FNameTable& Table = GetNameTable();
		FScopeLock ScopeLock(&Table.Lock);
		return Table.Entries.Contains(GetChunkId(Name));
	}

	UObject* FindPublisher(const FRenderResourceHandle& Name)
	{
		check(IsInGameThread());
		FNameTable& Table = GetNameTable();
		FScopeLock ScopeLock(&Table.Lock);
		const FNameTableEntry* Entry = Table.Entries.Find(GetChunkId(Name));
		return Entry != nullptr ? Entry->WeakPublisher.Get() : nullptr;
	}
}

#endif
