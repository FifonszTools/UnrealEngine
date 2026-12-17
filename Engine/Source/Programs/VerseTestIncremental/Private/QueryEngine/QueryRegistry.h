// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryArguments.h"
#include "QueryEngine/QueryCounters.h"
#include "QueryEngine/QueryHash.h"

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/Platform.h"
#include "Memory/MemoryView.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Tuple.h"

#include <type_traits>
#include <utility>

class IQueryContext;
class IQuerySession;

// Calls the query function at the address. Arguments are the packed arguments of the request.
using FQueryInvoker = void(UPTRINT Function, IQueryContext& Context, const FQueryHash& OutputIdentity, FMemoryView Arguments);

enum class EQueryValidation : uint8
{
	Dependencies, // Out of date when a handle it opened changes content
	External,     // Opens nothing the session tracks. Out of date when the host says so, see IQuerySession::BeginSession.
};

// What a session knows of one query function. IQuerySession::RegisterQuery makes it, or starts it over if the session
// has it already, and returns it for the setters to be chained.
class FQueryRegistration
{
public:
	template <typename TOutput, typename... TInputs>
	FQueryRegistration(void (*InFunction)(IQueryContext&, TOutput, TInputs...), const ANSICHAR* InName)
		: Name(InName)
		, BaseIdentity(MakeBaseIdentity(InName, DescribeSignature<TOutput, TInputs...>()))
		, Function(reinterpret_cast<UPTRINT>(InFunction))
		, Invoke(&InvokeFunction<TOutput, TInputs...>)
		, GetArgumentsSchemaHash(&HashArgumentsSchema<TInputs...>)
	{
	}

	~FQueryRegistration();

	FQueryRegistration(const FQueryRegistration&) = delete;
	FQueryRegistration& operator=(const FQueryRegistration&) = delete;

	// Required, at least once. Each call feeds one more number to the version hash, so their order counts.
	// Add the query's own number, bumped when its code changes, then one per piece of shared code it uses.
	FQueryRegistration& AddVersion(uint32 InVersion);

	// See EQueryValidation::External
	FQueryRegistration& SetExternal();

	// Gives the query a struct that it reads with IQueryContext::GetQueryData: what it uses that is compiled into the
	// program, such as a table. One per type. The struct's saved bytes are kept, and what a query reads is loaded from them.
	template <Ness::CttiReflected TData>
	FQueryRegistration& AddData(const TData& InData)
	{
		AddDataBytes(&TDataItemType<TData>, TDataItemType<TData>.Save(&InData));
		return *this;
	}

	// Back to what the constructor made, for the setters to be called again
	void Initialize();

	// Makes ReuseResult. The setters cannot be called after it, until Initialize.
	void Finalize();

	// False from RegisterQuery or Initialize until Finalize
	bool IsFinalized() const { return !ReuseResult.IsZero(); }

	// Of every number given to AddVersion, in order
	const FQueryHash& GetVersionHash() const { return VersionHash; }
	EQueryValidation GetValidation() const { return Validation; }

	// Hash of the version hash, of the validation, of the schema of the arguments, and of the type name, schema and
	// saved bytes of each struct of data. Not part of the identity.
	// A result is reused only while this is what it was when the query ran. Must be finalized.
	const FQueryHash& GetReuseResult() const;

	// The struct of the type, loaded from its saved bytes when it is first read and the same for every query that reads
	// it, until Initialize. Asserts if none was added.
	const void* GetData(const FDataItemType* Type) const;

	const ANSICHAR* const Name;

	// Hash of the name and the signature. The start of the identity of every execution of this query.
	const FQueryHash BaseIdentity;

	// Address of the query function
	const UPTRINT Function;

	FQueryInvoker* const Invoke;

	// Of the executions and requests of this query, since the session was created
	FQueryCounters Counters;

private:
	// The Ness names of the output and input types, in order. The output counts as the handle that reads it.
	template <typename TOutput, typename... TInputs>
	static FString DescribeSignature()
	{
		using FSignature = TQueryArguments<decltype(ToReadHandle(std::declval<std::decay_t<TOutput>>())), std::decay_t<TInputs>...>;
		const Ness::FSplitStructId Id = Ness::GetStructId<FNessIds, FSignature>();
		return GetNessGlobals().Debug.Print(Id.DeclId);
	}

	template <typename TOutput, typename... TInputs>
	static void InvokeFunction(UPTRINT Function, IQueryContext& Context, const FQueryHash& OutputIdentity, FMemoryView Arguments)
	{
		std::decay_t<TOutput> OutHandle;
		OutHandle.Identity = OutputIdentity;

		// The arguments only exist as values while the query runs
		TTuple<TLoadedQueryArgument<std::decay_t<TInputs>>...> LoadedArguments;
		FQueryArgumentReader Reader(Arguments);
		VisitTupleElements([&Reader](auto& Argument)
		{
			Argument.Unpack(Reader);
		}, LoadedArguments);
		check(Reader.IsAtEnd());

		LoadedArguments.ApplyAfter([Function, &Context, &OutHandle](const TLoadedQueryArgument<std::decay_t<TInputs>>&... Loaded)
		{
			reinterpret_cast<void (*)(IQueryContext&, TOutput, TInputs...)>(Function)(Context, OutHandle, Loaded.Get()...);
		});
	}

	// See HashNessSchema, and HashPackedSchema for each input that is packed. Zero for a query with no inputs.
	template <typename... TInputs>
	static FQueryHash HashArgumentsSchema()
	{
		if constexpr (sizeof...(TInputs) == 0)
		{
			return FQueryHash();
		}
		else if constexpr ((CUsesPackedSerializer<std::decay_t<TInputs>> || ...))
		{
			FQueryHashBuilder Builder;
			const FQueryHash NessSchema = HashNessSchema<TQueryArguments<std::decay_t<TInputs>...>>();
			Builder.Update(NessSchema);
			(HashPackedArgumentSchema<std::decay_t<TInputs>>(Builder), ...);
			return Builder.Finalize();
		}
		else
		{
			return HashNessSchema<TQueryArguments<std::decay_t<TInputs>...>>();
		}
	}

	template <typename TInput>
	static void HashPackedArgumentSchema(FQueryHashBuilder& Builder)
	{
		if constexpr (CUsesPackedSerializer<TInput>)
		{
			const FQueryHash Schema = HashPackedSchema<TInput>();
			Builder.Update(Schema);
		}
	}

	static FQueryHash MakeBaseIdentity(const ANSICHAR* Name, const FString& Signature);

	// Of the query's TQueryArguments: the structs and enums its inputs are saved as
	FQueryHash (*const GetArgumentsSchemaHash)();

	void AddDataBytes(const FDataItemType* Type, TArray64<uint8>&& Bytes);

	struct FData
	{
		const FDataItemType* Type = nullptr;

		// The struct as its type saves it
		TArray64<uint8> Bytes;

		// Live object, a cache. Loaded from the bytes when first read.
		mutable void* Object = nullptr;
	};

	void DestroyLiveData();

	// Zero until AddVersion is called
	FQueryHash VersionHash;

	EQueryValidation Validation = EQueryValidation::Dependencies;

	// One per type
	TArray<FData> Data;

	FQueryHash ReuseResult;
};

// Names a function that registers queries with IQuerySession::RegisterQuery. A session calls it in every BeginSession,
// so it must give the same registrations whenever what it reads outside the program is unchanged.
// Declare one static instance in each file of queries.
class FQueryRegistrar
{
public:
	using FRegisterQueries = void(IQuerySession& Session);

	explicit FQueryRegistrar(FRegisterQueries* InRegisterQueries);

	FQueryRegistrar(const FQueryRegistrar&) = delete;
	FQueryRegistrar& operator=(const FQueryRegistrar&) = delete;

	// The first of every registrar of the process, null if there is none
	static const FQueryRegistrar* GetFirst();

	FRegisterQueries* const RegisterQueries;

	// Null for the last
	const FQueryRegistrar* const Next;
};
