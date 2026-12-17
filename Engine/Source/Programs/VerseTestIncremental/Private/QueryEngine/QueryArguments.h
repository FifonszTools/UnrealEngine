// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/NessBlob.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "Delegates/IntegerSequence.h"
#include "HAL/Platform.h"
#include "Memory/MemoryView.h"
#include "Misc/AssertionMacros.h"
#include "NessLoadMember.h"
#include "NessSaveMember.h"
#include "NessSpecify.h"
#include "Templates/Tuple.h"
#include "uLang/Common/Text/UTF8String.h"

#include <string_view>
#include <tuple>
#include <type_traits>

// Writes the arguments of a request, one after the other
class FQueryArgumentWriter
{
public:
	explicit FQueryArgumentWriter(TArray64<uint8>& InBytes);

	void Write(const void* Data, uint64 Size);

	// The size, then the bytes
	void WriteSized(const void* Data, uint64 Size);

private:
	TArray64<uint8>& Bytes;
};

// Reads what FQueryArgumentWriter wrote, in the same order
class FQueryArgumentReader
{
public:
	explicit FQueryArgumentReader(FMemoryView InBytes);

	void Read(void* OutData, uint64 Size);

	// The bytes of WriteSized
	FMemoryView ReadSized();

	bool IsAtEnd() const { return Remaining.IsEmpty(); }

private:
	FMemoryView Remaining;
};

// How an argument of a type is written and read. Each has a fixed size or its size before it, so that two lists of
// arguments of the same types have the same bytes only if every argument does.
// A struct is saved by itself, as a handle saves it: packed if its type is, see CUsesPackedSerializer, else its Ness blob.
template <typename T>
struct TQueryArgumentPacker
{
	static void Pack(FQueryArgumentWriter& Writer, const T& Value)
	{
		if constexpr (CUsesPackedSerializer<T>)
		{
			const TArray64<uint8> Packed = PackData(Value);
			Writer.WriteSized(Packed.GetData(), static_cast<uint64>(Packed.Num()));
		}
		else
		{
			const TArray64<uint8> Blob = SaveNessBlob(Value);
			Writer.WriteSized(Blob.GetData(), static_cast<uint64>(Blob.Num()));
		}
	}

	static void Unpack(FQueryArgumentReader& Reader, T& OutValue)
	{
		static_assert(!CUsesPackedSerializer<T>, "A packed argument is not loaded into a value: it is read in place, see TLoadedQueryArgument.");
		const bool bLoaded = LoadNessBlob(Reader.ReadSized(), OutValue);
		check(bLoaded);
	}
};

// A number or an enum is its bytes
template <typename T>
	requires (std::is_arithmetic_v<T> || std::is_enum_v<T>)
struct TQueryArgumentPacker<T>
{
	static void Pack(FQueryArgumentWriter& Writer, const T& Value)
	{
		Writer.Write(&Value, sizeof(T));
	}

	static void Unpack(FQueryArgumentReader& Reader, T& OutValue)
	{
		Reader.Read(&OutValue, sizeof(T));
	}
};

// A handle is its identity
template <typename T>
	requires std::is_base_of_v<TQueryHandleUntyped, T>
struct TQueryArgumentPacker<T>
{
	static void Pack(FQueryArgumentWriter& Writer, const T& Value)
	{
		Writer.Write(Value.Identity.GetBytes(), sizeof(FQueryHash::ByteArray));
	}

	static void Unpack(FQueryArgumentReader& Reader, T& OutValue)
	{
		Reader.Read(OutValue.Identity.GetBytes(), sizeof(FQueryHash::ByteArray));
	}
};

template <>
struct TQueryArgumentPacker<uLang::CUTF8String>
{
	static void Pack(FQueryArgumentWriter& Writer, const uLang::CUTF8String& Value);
	static void Unpack(FQueryArgumentReader& Reader, uLang::CUTF8String& OutValue);
};

// An argument of a request for as long as its query runs: what the query function is called with
template <typename T>
struct TLoadedQueryArgument
{
	void Unpack(FQueryArgumentReader& Reader)
	{
		TQueryArgumentPacker<T>::Unpack(Reader, Value);
	}

	const T& Get() const { return Value; }

	T Value{};
};

// A packed argument is read in place. The bytes are a copy, as the arguments of a request are not aligned.
template <CUsesPackedSerializer T>
struct TLoadedQueryArgument<T>
{
	void Unpack(FQueryArgumentReader& Reader)
	{
		const FMemoryView Packed = Reader.ReadSized();
		Bytes = TArray64<uint8>(static_cast<const uint8*>(Packed.GetData()), static_cast<int64>(Packed.GetSize()));
	}

	const T& Get() const { return *ViewPackedData<T>(MakeMemoryView(Bytes)); }

	TArray64<uint8> Bytes;
};

// The arguments of a request, read into the input types of its query
template <typename... Ts>
void UnpackQueryArguments(FMemoryView Bytes, TTuple<Ts...>& OutArguments)
{
	FQueryArgumentReader Reader(Bytes);
	VisitTupleElements([&Reader]<typename T>(T& Argument)
	{
		TQueryArgumentPacker<T>::Unpack(Reader, Argument);
	}, OutArguments);
	check(Reader.IsAtEnd());
}

// The input types of a query, as one struct that Ness knows: it names the signature and has the schema of the
// arguments. A request does not make one, see TQueryArgumentPacker.
template <typename... Ts>
struct TQueryArguments
{
	TTuple<Ts...> Values;
};

// One member per argument, named by its position.
template <typename... Ts>
struct TQueryArgumentsNessBinding : Ness::ICustomBinding
{
	using Type = TQueryArguments<Ts...>;
	static constexpr uint32 N = sizeof...(Ts);

	const Ness::FMemberId MemberIds[N];
	const TTuple<Ness::TMemberSerializer<Ts>...> Serializers;

	template <class Ids>
	TQueryArgumentsNessBinding(Ness::TCustomSpecifier<Ids, N>& Spec)
		: TQueryArgumentsNessBinding(Spec, TMakeIntegerSequence<uint32, sizeof...(Ts)>())
	{
	}

	template <class Ids, uint32... Indices>
	TQueryArgumentsNessBinding(Ness::TCustomSpecifier<Ids, N>& Spec, TIntegerSequence<uint32, Indices...>)
		: MemberIds{Ids::IndexNumeral(static_cast<uint16>(Indices))...}
		, Serializers(Ness::TMemberSerializer<Ts>(Spec, MakeArrayView({MemberIds[Indices]}))...)
	{
		Spec.SetMembers(Serializers.template Get<Indices>().SpecMember()...);
	}

	void Save(Ness::FMemberBuilder& Dst, const Type& Src, const Type* Default, const Ness::FSaveContext& Context) const
	{
		SaveMembers(Dst, Src, Context, TMakeIntegerSequence<uint32, sizeof...(Ts)>());
	}

	void Load(Type& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
	{
		Ness::FMemberLoader Members(Src);
		LoadMembers(Dst, Members, Method, TMakeIntegerSequence<uint32, sizeof...(Ts)>());
	}

	template <typename TContext>
	bool Diff(const Type& A, const Type& B, TContext& Context) const
	{
		return DiffMembers(A, B, Context, TMakeIntegerSequence<uint32, sizeof...(Ts)>());
	}

private:
	template <uint32... Indices>
	void SaveMembers(Ness::FMemberBuilder& Dst, const Type& Src, const Ness::FSaveContext& Context, TIntegerSequence<uint32, Indices...>) const
	{
		(Dst.Add(MemberIds[Indices], Serializers.template Get<Indices>().SaveMember(Src.Values.template Get<Indices>(), Context)), ...);
	}

	template <uint32... Indices>
	void LoadMembers(Type& Dst, Ness::FMemberLoader& Members, Ness::ECustomLoadMethod Method, TIntegerSequence<uint32, Indices...>) const
	{
		if (Method == Ness::ECustomLoadMethod::Construct)
		{
			(Serializers.template Get<Indices>().ConstructAndLoadMember(&Dst.Values.template Get<Indices>(), Members), ...);
		}
		else
		{
			(Serializers.template Get<Indices>().LoadMember(Dst.Values.template Get<Indices>(), Members), ...);
		}
	}

	template <typename TContext, uint32... Indices>
	bool DiffMembers(const Type& A, const Type& B, TContext& Context, TIntegerSequence<uint32, Indices...>) const
	{
		return (Serializers.template Get<Indices>().DiffMember(A.Values.template Get<Indices>(), B.Values.template Get<Indices>(), MemberIds[Indices], Context) || ...);
	}
};

namespace Ness
{
template <typename... Ts>
struct TTypename<TQueryArguments<Ts...>>
{
	inline static constexpr std::string_view DeclName = "QueryArguments";
	using Parameters = std::tuple<Ts...>;
};
template <typename... Ts> struct TOccupancyOf<TQueryArguments<Ts...>> : FRequireAll {};
template <typename... Ts> struct TCustomBind<TQueryArguments<Ts...>> { using Type = TQueryArgumentsNessBinding<Ts...>; };
} // namespace Ness

// The arguments' own types are bound before the struct that holds them.
template <typename... Ts>
struct TBindNessMember<TQueryArguments<Ts...>>
{
	static void Bind()
	{
		(TBindNessMember<Ts>::Bind(), ...);
		Ness::BindCustomStructOnce<TQueryArguments<Ts...>, TQueryArgumentsNessBinding<Ts...>, FNessRuntime>();
	}
};
