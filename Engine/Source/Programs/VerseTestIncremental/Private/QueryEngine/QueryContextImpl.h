// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"

class FQueryContext final : public IQueryContext
{
public:
	FQueryContext(IQuerySession& InSession, const FIoHash& InQueryIdentity, const FQueryRegistration& InRegistration);
	FQueryContext(const FQueryContext&) = delete;
	FQueryContext& operator=(const FQueryContext&) = delete;

	virtual IQueryFileSystem& GetFileSystem() override;

	virtual IQuerySession& GetSession() override;

	virtual void NotifyHandleOpened(const FIoHash& Identity, const FDataItemType* ReaderType, bool bReadsContent, const FIoHash& ContentHash, void* Object) override;
	virtual bool FindOpenedHandle(const FIoHash& Identity, const FDataItemType* ReaderType, bool bReadsContent, FDataItemRead& OutRead) override;

	virtual void FinalizeHandle(const FIoHash& Identity, TArray64<uint8>&& Saved, const FDataItemType* Type) override;
	virtual void FinalizeHandleBytes(const FIoHash& Identity, TArray64<uint8>&& Bytes) override;
	virtual void FinalizeHandleEmpty(const FIoHash& Identity) override;
	virtual void FinalizeHandleForward(const FIoHash& Identity, const FIoHash& Target) override;

	virtual void Suspend(const TQueryHandleUntyped& WaitingOnHandle) override;

	// Handles the query read, each once, in the order it first read them
	TArray<FOpenedHandle> OpenedHandles;

	// Where each handle is in OpenedHandles, while the query runs
	TMap<FIoHash, int32> OpenedHandleIndices;

	// The value of a handle the query read
	struct FOpenedValue
	{
		// Type the query last read the value as, null if it has not read it as one
		const FDataItemType* Type = nullptr;

		// The value as Type, null if the handle is empty
		void* Object = nullptr;
	};

	// The value of each handle of OpenedHandles, at the same index, while the query runs
	TArray<FOpenedValue> OpenedValues;

	// Types the query read handles as, each once
	TArray<const FDataItemType*> OpenedTypes;

	// Handle the query suspended on, zero if none
	FIoHash WaitingOnIdentity;

	// Handles the query made, in order. The first is its output.
	TArray<FIoHash> CreatedHandles;

protected:
	virtual const void* GetQueryData(const FDataItemType* Type) override;
	virtual FIoHash CreateHandleIdentity() override;
	virtual FIoHash CreateKeyedHandleIdentity(const FIoHash& Key) override;

private:
	// Asserts that the handle is one the query produces
	void CheckProducesHandle(const FIoHash& Identity) const;

	IQuerySession& Session;

	// Identity of the query that runs in the context
	const FIoHash QueryIdentity;

	const FQueryRegistration& Registration;

	// Index of the next handle made without a key. 0 is the output.
	uint32 NextHandleIndex = 1;

	// Those of CreatedHandles made with a key
	TSet<FIoHash> KeyedHandles;
};
