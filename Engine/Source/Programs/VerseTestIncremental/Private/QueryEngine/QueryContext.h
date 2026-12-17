// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHandle.h"
#include "QueryEngine/QuerySession.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

class IQueryContext;
class IQueryFileSystem;
class IQuerySession;
struct FDirectoryListing;

extern IQueryContext* GCurrentQueryContext;

class IQueryContext
{
public:
	virtual ~IQueryContext() = default;

	/**
	 * Asks for the output of a sub-query. The sub-query does not run until the output is demanded, which reading it does.
	 * See IQuerySession::RequestQuery.
	 */
	template <typename... TParams, typename... TArgs>
	auto Execute(void (*Function)(IQueryContext&, TParams...), TArgs&&... Args)
	{
		return GetSession().RequestQuery(Function, Forward<TArgs>(Args)...);
	}

	/**
	 * As Execute, and demands the output, see TQueryHandleUntyped::Demand: for an output the calling query goes on to read.
	 * The sub-query is queued, and runs after the calling query returns or suspends.
	 */
	template <typename... TParams, typename... TArgs>
	auto ExecuteAndDemand(void (*Function)(IQueryContext&, TParams...), TArgs&&... Args)
	{
		auto Output = GetSession().RequestQuery(Function, Forward<TArgs>(Args)...);
		Output.Demand();
		return Output;
	}

	template <typename T>
	TOutputHandle<T> CreateHandle()
	{
		TOutputHandle<T> Handle;
		Handle.Identity = CreateHandleIdentity();
		return Handle;
	}

	// A handle whose identity is the query's and Key, a Ness-reflected struct, and not the order of creation.
	// A query makes one handle per key. One that a later run does not make is orphaned.
	template <typename T, typename TKey>
	TOutputHandle<T> CreateHandle(const TKey& Key)
	{
		TOutputHandle<T> Handle;
		Handle.Identity = CreateKeyedHandleIdentity(MakeMemoryView(SaveNessBlob(Key)));
		return Handle;
	}

	// Bytes of the file at its current hash, empty if it cannot be opened. Does not suspend.
	TQueryHandleUntyped ReadFile(const uLang::CUTF8String& Path);

	// Entries of the directory at its current hash, empty if it cannot be enumerated. Does not suspend.
	TQueryHandle<FDirectoryListing> ListDirectory(const uLang::CUTF8String& Path, bool bRecurse);

	// The struct of the type that the query's registration was given with AddData, loaded from its saved bytes.
	// The registration keeps it: every run of the query reads the same one.
	template <typename T>
	const T* GetQueryData()
	{
		return static_cast<const T*>(GetQueryData(&TDataItemType<T>));
	}

	virtual IQueryFileSystem& GetFileSystem() = 0;

	virtual IQuerySession& GetSession() = 0;

	/**
	 * The query read the handle, which is finalized. ReaderType is the type it read the value as, null if it did not read a typed value.
	 * bReadsContent is false if it only asked whether the handle is empty: it then depends on that alone.
	 * ContentHash is the handle's, zero if it is empty. Object is the value as ReaderType, null if there is none.
	 */
	virtual void NotifyHandleOpened(const FIoHash& Identity, const FDataItemType* ReaderType, bool bReadsContent, const FIoHash& ContentHash, void* Object) = 0;

	/**
	 * What the handle gave when the query made this same read of it before: of its content or of its emptiness, as this type.
	 * False if it did not, and the read then goes to the session.
	 */
	virtual bool FindOpenedHandle(const FIoHash& Identity, const FDataItemType* ReaderType, bool bReadsContent, FDataItemRead& OutRead) = 0;

	/** See IQuerySession::FinalizeDataItem. */
	virtual void FinalizeHandle(const FIoHash& Identity, TArray64<uint8>&& Saved, const FDataItemType* Type) = 0;
	virtual void FinalizeHandleBytes(const FIoHash& Identity, TArray64<uint8>&& Bytes) = 0;
	virtual void FinalizeHandleEmpty(const FIoHash& Identity) = 0;
	virtual void FinalizeHandleForward(const FIoHash& Identity, const FIoHash& Target) = 0;

	virtual void Suspend(const TQueryHandleUntyped& WaitingOnHandle) = 0;

protected:
	virtual const void* GetQueryData(const FDataItemType* Type) = 0;

	/** Makes the slot of the query's next handle. */
	virtual FIoHash CreateHandleIdentity() = 0;

	/** Makes the slot of the query's handle for Key. */
	virtual FIoHash CreateKeyedHandleIdentity(FMemoryView Key) = 0;
};
