// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryArguments.h"
#include "QueryEngine/QueryHandle.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "HAL/Platform.h"
#include "Memory/MemoryView.h"
#include "Templates/UniquePtr.h"
#include "Templates/Tuple.h"
#include "Templates/UnrealTemplate.h"

#include <type_traits>

class IQueryContext;
class IQueryFileSystem;

enum class EDataItemState : uint8
{
	Pending, // Not filled in yet
	Finalized, // Readable. Empty if it was finalized with no value.
	Orphaned, // Its query ran again and did not make it. Reading it asserts.
};

enum class EQueryExecutionState : uint8
{
	NotRequested, // Never asked for
	Requested,    // Asked for, and no handle it produces is demanded. Queued when one is.
	Queued,       // Waiting for its inputs
	Executing,    // Started, running or suspended
	Completed,
	Stale,        // Invalidated, has no result. Runs when a handle it produces is next demanded.
	Suspect,      // Invalidated, kept its result. Checked when a handle it produces is next demanded.
	Checking,     // Was suspect. Reused if every handle it opened has the content hash it saw, queued to run otherwise.
};

// A handle as one walk of its forwards finds it
struct FDataItemRead
{
	// Of the handle at the end of the forwards
	EDataItemState State = EDataItemState::Pending;

	// The handle is forwarded, see IQuerySession::GetDataItemForward
	bool bForwarded = false;

	// Zero if the handle is not finalized, or has no value
	FQueryHash ContentHash;

	// The value, where the read gave the type to read it as. Null if the handle is not finalized, or has no value.
	void* Object = nullptr;
};

struct FQueryRequest
{
	FQueryHash BaseIdentity; // corresponds to FQueryRegistration::BaseIdentity
	FQueryHash Identity; // Hash of the BaseIdentity and its input argument values
	TArray<FQueryHash> InputHandleDependencies; // Handles passed as direct arguments, except lazy and null ones. Must all be finalized before the query can start
	TArray64<uint8> Arguments; // The input arguments, packed (TQueryArgumentPacker)
};

struct FOpenedHandle
{
	FQueryHash Identity;
	FQueryHash ContentHash;
	bool bDependsOnEmptiness = false; // The query asked whether ContentHash is zero
	bool bDependsOnContent = false; // The query read the value, or ContentHash itself
};

// A type the query read a handle as, and its layout at the time
struct FOpenedSchema
{
	FString TypeName; // Ness name
	FQueryHash Hash; // See HashNessSchema
};

struct FQueryResult
{
	TArray<FQueryHash> HandleContentHashes; // Of each of FExecutionRecord::CreatedHandles. Zero for a forwarded one.
	TArray<FQueryHash> HandleForwards; // Handle each was forwarded to. Zero if it was finalized.
	TArray<FQueryHash> MetadataContentHashes; // As HandleContentHashes, of the metadata of each handle. Zero for none.
	TArray<FQueryHash> MetadataForwards; // As HandleForwards, of the metadata of each handle
	TArray<FOpenedHandle> OpenedHandles;
	TArray<FOpenedSchema> OpenedSchemas;
	FQueryHash ReuseResult; // FQueryRegistration::GetReuseResult when the query ran
};

struct FExecutionRecord;

// Of a query that has a result, one for each handle it opened: where it is among the queries that opened that handle
struct FOpenerLink
{
	FExecutionRecord* Opener = nullptr;

	FOpenerLink* Next = nullptr;

	// Null of the first, which the handle points to
	FOpenerLink* Previous = nullptr;
};

struct FExecutionRecord
{
	EQueryExecutionState State = EQueryExecutionState::Requested;

	FQueryRequest Request;
	FQueryResult Result;

	// Handles the last run made, its output first. Kept when the result is not.
	TArray<FQueryHash> CreatedHandles;

	// One for each of Result.OpenedHandles, in order. Not resized while linked: the links point into it.
	TArray<FOpenerLink> OpenerLinks;

	// Where the session goes on from when it next looks at the query: those before it need no more looking at.
	// Of a queued query, the index of the first of its inputs that may not be finalized.
	// Of one that is checked, the index of the first handle the old run opened that is still to compare.
	int32 NextDependencyIndex = 0;

	// The one after it in the list it is in, see TQueryList
	FExecutionRecord* Next = nullptr;

	// The session has it among its external queries
	bool bListedAsExternal = false;
};

// A completed query registered as EQueryValidation::External
struct FExternalQuery
{
	FQueryHash Identity;
	FQueryHash BaseIdentity;

	// Of the handle its output is read from
	FQueryHash OutputIdentity;

	// Its packed arguments, see UnpackQueryArguments. Lives as long as the session.
	FMemoryView Arguments;
};

struct FQueryCounters
{
	uint64 NumRun = 0;
	uint64 NumRevalidated = 0;
	uint64 NumReusedFinished = 0;
	uint64 NumReusedInProgress = 0;

	FQueryCounters operator+(const FQueryCounters& Other) const
	{
		return FQueryCounters{NumRun + Other.NumRun, NumRevalidated + Other.NumRevalidated, NumReusedFinished + Other.NumReusedFinished, NumReusedInProgress + Other.NumReusedInProgress};
	}

	FQueryCounters operator-(const FQueryCounters& Other) const
	{
		return FQueryCounters{NumRun - Other.NumRun, NumRevalidated - Other.NumRevalidated, NumReusedFinished - Other.NumReusedFinished, NumReusedInProgress - Other.NumReusedInProgress};
	}
};

// The counters of one registered query
struct FNamedQueryCounters
{
	const ANSICHAR* Name = nullptr;
	FQueryCounters Counters;
};

class IQuerySession
{
public:
	virtual ~IQuerySession() = default;

	/**
	 * Asks for the output of a query. The query's parameter after the context is its output handle, the rest are its
	 * inputs and are what is passed here. Returns the handle to read the output from.
	 * Nothing is queued: the query is checked or run once a handle it produces is demanded, see DemandDataItem.
	 * Reading the output demands it.
	 */
	template <typename TOutput, typename... TInputs, typename... TArgs>
	auto RequestQuery(void (*Function)(IQueryContext&, TOutput, TInputs...), TArgs&&... Args)
	{
		static_assert(std::is_base_of_v<FOutputHandleUntyped, std::decay_t<TOutput>>, "A query's parameter after the context must be its output handle.");
		static_assert(sizeof...(TArgs) == sizeof...(TInputs), "Pass one argument per input parameter of the query.");

		FQueryRequest Query;
		Query.BaseIdentity = FindQueryRegistration(Function).BaseIdentity;

		FQueryArgumentWriter Writer(Query.Arguments);
		(PackArgument<std::decay_t<TInputs>>(Query, Writer, Forward<TArgs>(Args)), ...);

		FQueryHashBuilder IdentityBuilder;
		IdentityBuilder.Update(Query.BaseIdentity);
		IdentityBuilder.Update(Query.Arguments.GetData(), static_cast<uint64>(Query.Arguments.Num()));
		Query.Identity = IdentityBuilder.Finalize();

		std::decay_t<TOutput> OutHandle;
		OutHandle.Identity = MakeQueryOutputIdentity(Query.Identity);

		switch (GetQueryExecutionState(Query.Identity))
		{
		case EQueryExecutionState::NotRequested:
			AddQuery(MoveTemp(Query));
			break;
		case EQueryExecutionState::Stale:
		case EQueryExecutionState::Suspect:
			break;
		case EQueryExecutionState::Requested:
		case EQueryExecutionState::Queued:
		case EQueryExecutionState::Checking:
		case EQueryExecutionState::Executing:
		case EQueryExecutionState::Completed:
			CountReusedRequest(Query.Identity);
			break;
		}

		return ToReadHandle(OutHandle);
	}

	/**
	 * Call before the requests of a build, with no query in progress. The first call makes the queries known, so none
	 * can be requested or found before it.
	 * Calls the function of every FQueryRegistrar. A query the session has already is the same registration, started
	 * over, so its version and data are what this call gave it; a result made under others is stale.
	 * Destroys every live object; one is loaded again when its handle is read. Then runs the stale check, see InvalidateQueries.
	 * ChangedExternalQueries are the identities of the external queries that would not give the output they have.
	 * The session cannot tell, so the host works them out from GetExternalQueries. The others keep their results.
	 */
	virtual void BeginSession(TConstArrayView<FQueryHash> ChangedExternalQueries) = 0;

	/** Every completed external query. */
	virtual TArray<FExternalQuery> GetExternalQueries() const = 0;

	/**
	 * Resolves Target: checks or runs the query that produces it and whatever that asks for, until nothing is left
	 * to do. Target is finalized when this returns.
	 */
	virtual void Execute(const TQueryHandleUntyped& Target) = 0;

	/**
	 * For the function of an FQueryRegistrar only, which the session calls in BeginSession. Makes the query known
	 * to the session by Name, which no other query has. Chain the setters on what it returns: AddVersion is required.
	 * Every BeginSession must register the same queries, each once.
	 */
	template <typename TOutput, typename... TInputs>
	FQueryRegistration& RegisterQuery(void (*Function)(IQueryContext&, TOutput, TInputs...), const ANSICHAR* Name)
	{
		if (FQueryRegistration* Existing = ReinitializeQueryRegistration(reinterpret_cast<UPTRINT>(Function), Name))
		{
			return *Existing;
		}
		return AddQueryRegistration(MakeUnique<FQueryRegistration>(Function, Name));
	}

	/** Asserts if the function was not registered. */
	template <typename TFunction>
	const FQueryRegistration& FindQueryRegistration(TFunction* Function)
	{
		return FindQueryRegistrationByAddress(reinterpret_cast<UPTRINT>(Function));
	}

	virtual IQueryFileSystem& GetFileSystem() = 0;

	virtual EQueryExecutionState GetQueryExecutionState(const FQueryHash& QueryIdentity) = 0;

	/** Totals since the session was created. */
	virtual FQueryCounters GetQueryCounters() const = 0;

	/** The same for each query that was requested, in order of name. */
	virtual TArray<FNamedQueryCounters> GetQueryCountersByName() const = 0;

	/** A request found a query that was asked for before. */
	virtual void CountReusedRequest(const FQueryHash& QueryIdentity) = 0;

	/**
	 * Makes a pending slot that the query fills in, and the one of its metadata.
	 * The slots may be left from an earlier run of the query, pending or orphaned.
	 */
	virtual void CreateDataItem(const FQueryHash& Identity, const FQueryHash& ProducingQuery) = 0;

	/** Pending to finalized, with a typed value as Type saves it. The session has no object: a read loads one, unless Type is packed. */
	virtual void FinalizeDataItem(const FQueryHash& Identity, TArray64<uint8>&& Saved, const FDataItemType* Type) = 0;

	/** Pending to finalized, with raw bytes. */
	virtual void FinalizeDataItemBytes(const FQueryHash& Identity, TArray64<uint8>&& Bytes) = 0;

	/** Pending to finalized, with no value. */
	virtual void FinalizeEmptyDataItem(const FQueryHash& Identity) = 0;

	/**
	 * Pending to finalized, with a forward: the slot gets no value, and reads of it go to Target. Target may be pending or forwarded itself.
	 * The accessors below, except the producing query, read the slot at the end of the forwarding chain.
	 */
	virtual void ForwardDataItem(const FQueryHash& Identity, const FQueryHash& Target) = 0;

	/** The slot this one was forwarded to, zero if it was not forwarded. */
	virtual FQueryHash GetDataItemForward(const FQueryHash& Identity) = 0;

	/**
	 * The slot is going to be read: the query that fills it in is queued, to run or to be checked, unless it is
	 * already, and so is the one of each slot it is forwarded to, now or later. Waits for nothing.
	 */
	virtual void DemandDataItem(const FQueryHash& Identity) = 0;

	virtual EDataItemState GetDataItemState(const FQueryHash& Identity) = 0;

	/** Identity of the query that fills the handle in. */
	virtual FQueryHash GetDataItemProducingQuery(const FQueryHash& Identity) = 0;

	/**
	 * What a read of the slot needs, with one lookup of each slot in its forwarding chain.
	 * ReaderType is the type the value is read as, null to not read it. It must be the type the slot was finalized as, or a declared base of it.
	 */
	virtual FDataItemRead ReadDataItem(const FQueryHash& Identity, const FDataItemType* ReaderType) = 0;

	/** The slot must be finalized and hold raw bytes, not a typed value. No bytes if it is empty. */
	virtual FMemoryView GetDataItemBytes(const FQueryHash& Identity) = 0;

	/** The slot must be finalized. Zero if it is empty. */
	virtual FQueryHash GetDataItemContentHash(const FQueryHash& Identity) = 0;

protected:
	virtual FQueryRegistration& AddQueryRegistration(TUniquePtr<FQueryRegistration>&& Registration) = 0;

	/** The registration of the function from an earlier BeginSession, initialized again. Null if there is none. */
	virtual FQueryRegistration* ReinitializeQueryRegistration(UPTRINT Function, const ANSICHAR* Name) = 0;
	virtual const FQueryRegistration& FindQueryRegistrationByAddress(UPTRINT Function) = 0;

	/** Makes the execution record of the query, and creates the slot of its output. */
	virtual void AddQuery(FQueryRequest&& Query) = 0;

private:
	// Identity of the handle a query's output is read from
	static FQueryHash MakeQueryOutputIdentity(const FQueryHash& QueryIdentity);

	// Writes the argument of an input of type TInput, from where the caller has it
	template <typename TInput, typename TArg>
	static void PackArgument(FQueryRequest& Query, FQueryArgumentWriter& Writer, TArg&& Argument)
	{
		if constexpr (std::is_same_v<std::decay_t<TArg>, TInput>)
		{
			NoteInputHandle(Query, Argument);
			TQueryArgumentPacker<TInput>::Pack(Writer, Argument);
		}
		else
		{
			// Of another type: converted, as passing it to the query would
			PackArgument<TInput>(Query, Writer, TInput(Forward<TArg>(Argument)));
		}
	}

	// A handle passed directly as an argument must be filled in before the query runs, unless it is lazy or null.
	template <typename TArgument>
	static void NoteInputHandle(FQueryRequest& Query, const TArgument& Argument)
	{
		if constexpr (std::is_base_of_v<TQueryHandleUntyped, TArgument> && !TIsLazyQueryHandle<TArgument>)
		{
			if (!Argument.Identity.IsZero())
			{
				Query.InputHandleDependencies.Add(Argument.Identity);
			}
		}
	}
};
