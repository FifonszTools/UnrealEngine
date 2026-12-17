// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QueryHandle.h"

#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandleIdentity.h"
#include "QueryEngine/QuerySession.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

IQuerySession* GCurrentQuerySession = nullptr;

FIoHash MakeHandleIdentity(const FIoHash& QueryIdentity, uint32 Index)
{
	FIoHashBuilder Builder;
	Builder.Update(QueryIdentity.GetBytes(), sizeof(FIoHash::ByteArray));
	Builder.Update(&Index, sizeof(Index));
	return Builder.Finalize();
}

FIoHash MakeKeyedHandleIdentity(const FIoHash& QueryIdentity, FMemoryView Key)
{
	// With the tag it is longer than what MakeHandleIdentity hashes, and differs from what MakeMetadataIdentity does.
	static const ANSICHAR Tag[] = "Keyed";

	FIoHashBuilder Builder;
	Builder.Update(QueryIdentity.GetBytes(), sizeof(FIoHash::ByteArray));
	Builder.Update(Tag, sizeof(Tag));
	Builder.Update(Key.GetData(), Key.GetSize());
	return Builder.Finalize();
}

FIoHash MakeMetadataIdentity(const FIoHash& HandleIdentity)
{
	// Longer than what MakeHandleIdentity hashes, so the two never give the same identity.
	static const ANSICHAR Tag[] = "Metadata";

	FIoHashBuilder Builder;
	Builder.Update(HandleIdentity.GetBytes(), sizeof(FIoHash::ByteArray));
	Builder.Update(Tag, sizeof(Tag));
	return Builder.Finalize();
}

// Suspends the calling query until the handle is finalized, through any forwards. Returns the read of the finalized handle.
static FDataItemRead WaitUntilFinalized(const TQueryHandleUntyped& Handle, bool bReadsContent, const FDataItemType* ReaderType = nullptr)
{
	check(!Handle.Identity.IsZero());
	check(GCurrentQuerySession != nullptr);

	// A read the query made before gives the same again: a finalized handle does not change while the session runs.
	FDataItemRead Read;
	if (GCurrentQueryContext != nullptr)
	{
		if (GCurrentQueryContext->FindOpenedHandle(Handle.Identity, ReaderType, bReadsContent, Read))
		{
			return Read;
		}
	}

	// The session follows the forwards, and resumes the query once the handle at the end is finalized.
	Read = GCurrentQuerySession->ReadDataItem(Handle.Identity, ReaderType);
	for (; Read.State != EDataItemState::Finalized; Read = GCurrentQuerySession->ReadDataItem(Handle.Identity, ReaderType))
	{
		// The context is only null for the external host, which cannot suspend, so
		// we ask the session to resolve the handle before it goes on. This can happen
		// if no queries ran that actually opened the handle this session, so the handle
		// hasn't been bound yet, but the external host wants to read from it. This is
		// expected to just be a development crutch. The eventual solution would be to
		// make sure that all handles reachable from the ultimate output are bound before
		// returning.
		if (GCurrentQueryContext == nullptr)
		{
			GCurrentQuerySession->Execute(Handle);
			continue;
		}
		GCurrentQueryContext->Suspend(Handle);
	}

	if (GCurrentQueryContext != nullptr)
	{
		// Every handle in the chain is a dependency: a change to any of them changes what was read.
		GCurrentQueryContext->NotifyHandleOpened(Handle.Identity, ReaderType, bReadsContent, Read.ContentHash, Read.Object);
		if (Read.bForwarded)
		{
			for (FIoHash Link = GCurrentQuerySession->GetDataItemForward(Handle.Identity); !Link.IsZero(); Link = GCurrentQuerySession->GetDataItemForward(Link))
			{
				GCurrentQueryContext->NotifyHandleOpened(Link, ReaderType, bReadsContent, Read.ContentHash, Read.Object);
			}
		}
	}
	return Read;
}

FIoHash TQueryHandleUntyped::GetMetadataIdentity() const
{
	return Identity.IsZero() ? FIoHash() : MakeMetadataIdentity(Identity);
}

void TQueryHandleUntyped::Demand() const
{
	if (!Identity.IsZero())
	{
		check(GCurrentQuerySession != nullptr);
		GCurrentQuerySession->DemandDataItem(Identity);
	}
}

const void* TQueryHandleUntyped::GetUntyped(const FDataItemType* ReaderType) const
{
	if (Identity.IsZero())
	{
		return nullptr;
	}

	return WaitUntilFinalized(*this, true, ReaderType).Object;
}

bool TQueryHandleUntyped::IsEmpty() const
{
	return WaitUntilFinalized(*this, false).ContentHash.IsZero();
}

bool TQueryHandleUntyped::IsNullOrEmpty() const
{
	return Identity.IsZero() || IsEmpty();
}

FMemoryView TQueryHandleUntyped::GetBytes() const
{
	WaitUntilFinalized(*this, true);
	return GCurrentQuerySession->GetDataItemBytes(Identity);
}

FIoHash TQueryHandleUntyped::GetContentHash() const
{
	return WaitUntilFinalized(*this, true).ContentHash;
}

void FOutputHandleUntyped::FinalizeBytes(TArray64<uint8>&& Bytes) const
{
	check(!Identity.IsZero());
	check(GCurrentQueryContext != nullptr);
	GCurrentQueryContext->FinalizeHandleBytes(Identity, MoveTemp(Bytes));
	FinalizeMetadataEmpty();
}

void FOutputHandleUntyped::FinalizeEmpty() const
{
	check(!Identity.IsZero());
	check(GCurrentQueryContext != nullptr);
	GCurrentQueryContext->FinalizeHandleEmpty(Identity);
	FinalizeMetadataEmpty();
}

void FOutputHandleUntyped::FinalizeForward(const TQueryHandleUntyped& Target) const
{
	FinalizeForwardUntyped(Target);
	FinalizeMetadataEmpty();
}

void FOutputHandleUntyped::FinalizeForwardWithMetadata(const TQueryHandleUntyped& Target) const
{
	FinalizeForwardUntyped(Target);
	GCurrentQueryContext->FinalizeHandleForward(MakeMetadataIdentity(Identity), MakeMetadataIdentity(Target.Identity));
}

void FOutputHandleUntyped::FinalizeForwardUntyped(const TQueryHandleUntyped& Target) const
{
	check(!Identity.IsZero() && !Target.Identity.IsZero());
	check(GCurrentQueryContext != nullptr);
	GCurrentQueryContext->FinalizeHandleForward(Identity, Target.Identity);
}

void FOutputHandleUntyped::FinalizeMetadataUntyped(TArray64<uint8>&& Saved, const FDataItemType* Type) const
{
	check(!Identity.IsZero());
	check(GCurrentQueryContext != nullptr);
	GCurrentQueryContext->FinalizeHandle(MakeMetadataIdentity(Identity), MoveTemp(Saved), Type);
}

void FOutputHandleUntyped::FinalizeMetadataEmpty() const
{
	check(!Identity.IsZero());
	check(GCurrentQueryContext != nullptr);
	GCurrentQueryContext->FinalizeHandleEmpty(MakeMetadataIdentity(Identity));
}

void FOutputHandleUntyped::FinalizeUntyped(TArray64<uint8>&& Saved, const FDataItemType* Type) const
{
	check(!Identity.IsZero());
	check(GCurrentQueryContext != nullptr);
	GCurrentQueryContext->FinalizeHandle(Identity, MoveTemp(Saved), Type);
}
