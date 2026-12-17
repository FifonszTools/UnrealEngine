// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "HAL/Platform.h"
#include "HAL/UnrealMemory.h"
#include "Memory/MemoryView.h"
#include "NessBind.h"
#include "NessBindCpp.h"
#include "NessBindMember.h"
#include "NessBindUECore.h"
#include "NessCtti.h"
#include "NessDeclare.h"
#include "NessIndex.h"
#include "NessRegister.h"
#include "QueryEngine/NessCoreBindings.h"
#include "QueryEngine/QueryHash.h"
#include "NessTypes.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/NameTypes.h"

#include <array>
#include <type_traits>
#include <utility>

// Ness state shared by every save and load in the process
struct FNessGlobals
{
	Ness::TIdIndexer<Ness::UE::FSensitiveName> Names;
	Ness::FDebugIds Debug{Names};
	Ness::FEnumDeclarations Enums{Debug};
	Ness::FPredeclarations Predeclarations;
	Ness::FSchemaBindings Schemas{Debug, Predeclarations};
	Ness::FCustomBindingsBottom Customs{Debug, Predeclarations};
};

FNessGlobals& GetNessGlobals();

struct FNessIds
{
	static Ness::FNameId IndexName(FAnsiStringView Name) { return GetNessGlobals().Names.MakeName(FName(Name)); }
	static Ness::FMemberId IndexMember(FAnsiStringView Name) { return GetNessGlobals().Names.NameMember(FName(Name)); }
	static Ness::FMemberId IndexNumeral(uint16 Numeral) { return GetNessGlobals().Names.IndexMemberNumeral(Numeral); }
	static Ness::FNumeralSequence IndexNumerals(uint32 Num) { return GetNessGlobals().Names.IndexMemberNumerals(Num); }
	static Ness::FConcreteTypenameId IndexTypename(FAnsiStringView Name) { return GetNessGlobals().Names.NameType(FName(Name)); }
	static Ness::FConcreteTypenameId IndexDecimal(uint64 Parameter) { return GetNessGlobals().Names.IndexTypenameDecimal(Parameter); }
	static Ness::FFlatScopeId IndexScope(FAnsiStringView Name) { return GetNessGlobals().Names.NameScope(FName(Name)); }
	static Ness::FEnumId IndexEnum(Ness::FType Type) { return GetNessGlobals().Names.IndexEnum(Type); }
	static Ness::FStructId IndexStruct(Ness::FType Type) { return GetNessGlobals().Names.IndexStruct(Type); }
	static Ness::FFlatScopeId IndexNamespace(FAnsiStringView Name) { return IndexScope(Name); }
	static Ness::FIdIndexerBase& GetIndexer() { return GetNessGlobals().Names; }

	template <class Typename>
	static Ness::FScopeId GetOuterScope() { return Ness::NoId; }
};

// Pass to Ness::TScopedStructBinding to bind a reflected struct
struct FNessRuntime
{
	using Ids = FNessIds;

	template <class T>
	using CustomBindings = Ness::TCustomBind<T>;

	static Ness::FEnumDeclarations& GetEnums() { return GetNessGlobals().Enums; }
	static Ness::FPredeclarations& GetPredeclarations() { return GetNessGlobals().Predeclarations; }
	static Ness::FSchemaBindings& GetSchemas() { return GetNessGlobals().Schemas; }
	static Ness::FCustomBindings& GetCustoms() { return GetNessGlobals().Customs; }
	static Ness::FStaticRegistrations& GetStaticRegistrations();
};

// Binds the custom bindings that registered themselves during static init. Call once, before the first save or load.
void BindRegisteredNessTypes();

// Registers a hand-written custom binding of BINDING::Type, which must be named with Ness::TTypename.
// Use at namespace scope in a .cpp file.
#define NESS_BLOB_BIND_CUSTOM_STRUCT(BINDING) \
	static Ness::TResidentStructRegistration<Ness::TCustomBinding<BINDING::Type, BINDING>, FNessRuntime, &Ness::BindNamedCustomStruct<BINDING, FNessRuntime>> UE_JOIN(GNessCustomStruct, __COUNTER__)

// The struct's members. The blob does not say what it holds: it loads only as the type it was saved as, with the
// schema that type had then. See HashNessSchema.
TArray64<uint8> SaveNessBlobUntyped(const void* Struct, Ness::FSplitStructId Id);

// Struct must be a constructed instance of the type that was saved. The blob is not validated, so always true.
bool LoadNessBlobUntyped(FMemoryView Blob, void* Struct, Ness::FSplitStructId Id);

template <Ness::CttiReflected T>
void BindNessStructOnce();

// Binds what a member of a reflected struct needs: the member's type if it is a reflected struct or has a custom
// binding named by Ness::TCustomBind, or the element type if the member is a container of them.
template <typename TMember>
struct TBindNessMember
{
	static void Bind()
	{
		if constexpr (Ness::CttiReflected<TMember>)
		{
			BindNessStructOnce<TMember>();
		}
		else if constexpr (!std::is_void_v<typename Ness::TCustomBind<TMember>::Type>)
		{
			Ness::BindCustomStructOnce<TMember, typename Ness::TCustomBind<TMember>::Type, FNessRuntime>();
		}
	}
};

// An enum reflected with NESS_REFLECT_ENUM is declared, as one value per enumerator.
template <typename TMember>
	requires std::is_enum_v<TMember>
struct TBindNessMember<TMember>
{
	static void Bind()
	{
		static Ness::TScopedEnumDeclaration<TMember, Ness::EEnumMode::Flat, FNessRuntime> Declaration;
	}
};

template <typename TElement, typename TAllocator>
struct TBindNessMember<TArray<TElement, TAllocator>>
{
	static void Bind() { TBindNessMember<TElement>::Bind(); }
};

template <typename TElement, size_t Num>
struct TBindNessMember<TElement[Num]>
{
	static void Bind() { TBindNessMember<TElement>::Bind(); }
};

// Marks the bytes of a T at Bytes that hold a value. A reflected struct holds its reflected members, any other type
// is all value. What stays unmarked is padding, or a member that is not reflected.
template <typename T>
constexpr void MarkNessValueBytes(bool* Bytes)
{
	if constexpr (std::is_array_v<T>)
	{
		using TItem = std::remove_extent_t<T>;
		for (size_t Index = 0; Index < std::extent_v<T>; ++Index)
		{
			MarkNessValueBytes<TItem>(Bytes + Index * sizeof(TItem));
		}
	}
	else if constexpr (Ness::CttiReflected<T> && std::is_class_v<T>)
	{
		Ness::ForEachVar<Ness::CttiOf<T>>([Bytes]<class Var>()
		{
			MarkNessValueBytes<typename Var::Type>(Bytes + Var::Offset);
		});
	}
	else
	{
		for (size_t Index = 0; Index < sizeof(T); ++Index)
		{
			Bytes[Index] = true;
		}
	}
}

struct FNessPaddingRun
{
	uint32 Offset = 0;
	uint32 Size = 0;
};

// The number of runs of bytes in a T that hold no value. Writes them to OutRuns unless it is null.
template <typename T>
constexpr size_t FindNessPaddingRuns(FNessPaddingRun* OutRuns)
{
	bool Bytes[sizeof(T)] = {};
	MarkNessValueBytes<T>(Bytes);

	size_t Num = 0;
	for (size_t Begin = 0; Begin < sizeof(T);)
	{
		if (Bytes[Begin])
		{
			++Begin;
			continue;
		}

		size_t End = Begin;
		while (End < sizeof(T) && !Bytes[End])
		{
			++End;
		}
		if (OutRuns != nullptr)
		{
			OutRuns[Num] = FNessPaddingRun{static_cast<uint32>(Begin), static_cast<uint32>(End - Begin)};
		}
		++Num;
		Begin = End;
	}
	return Num;
}

// The padding of a T, through the reflected structs it has as members. In order, and no two runs touch.
template <typename T>
inline constexpr std::array<FNessPaddingRun, FindNessPaddingRuns<T>(nullptr)> TNessPaddingRuns = []()
{
	std::array<FNessPaddingRun, FindNessPaddingRuns<T>(nullptr)> Runs{};
	FindNessPaddingRuns<T>(Runs.data());
	return Runs;
}();

// Zeroes the padding of the struct at Item, so that equal values are equal bytes.
template <typename T>
void ZeroNessPadding(void* Item)
{
	[Item]<size_t... Index>(std::index_sequence<Index...>)
	{
		(FMemory::Memzero(static_cast<uint8*>(Item) + TNessPaddingRuns<T>[Index].Offset, TNessPaddingRuns<T>[Index].Size), ...);
	}(std::make_index_sequence<TNessPaddingRuns<T>.size()>());
}

// As ZeroNessPadding, for each of the Count structs at Items.
template <typename T>
void ZeroNessPaddingArray(void* Items, uint64 Count)
{
	for (uint8* Item = static_cast<uint8*>(Items); Count != 0; --Count, Item += sizeof(T))
	{
		ZeroNessPadding<T>(Item);
	}
}

using FZeroNessPaddingArray = void (*)(void* Items, uint64 Count);

// ZeroNessPaddingArray of T, null if a T has no padding.
template <typename T>
constexpr FZeroNessPaddingArray GetZeroNessPaddingArray()
{
	if constexpr (TNessPaddingRuns<T>.size() == 0)
	{
		return nullptr;
	}
	else
	{
		return &ZeroNessPaddingArray<T>;
	}
}

// Binds a struct reflected with NESS_REFLECT_STRUCT, and the reflected structs it has as members or in container
// members, for the life of the process. Ness does not bind those by itself.
template <Ness::CttiReflected T>
void BindNessStructOnce()
{
	// A struct can reach itself through its members
	static thread_local bool bBinding = false;
	if (bBinding)
	{
		return;
	}
	TGuardValue<bool> Binding(bBinding, true);

	struct FMembers
	{
		FMembers()
		{
			Ness::ForEachVar<Ness::CttiOf<T>>([]<class Var>()
			{
				TBindNessMember<typename Var::Type>::Bind();
			});
		}
	};
	static FMembers Members;
	static Ness::TScopedStructBinding<T, FNessRuntime> StructBinding;
}

// Makes T ready to save and load. T is a reflected struct, or a type whose custom binding is registered.
template <typename T>
void BindNessTypeOnce()
{
	TBindNessMember<T>::Bind();
}

// Hash of what a blob of the struct is written against: the schemas of the struct and of every struct and enum it
// reaches through its members, as Ness saves them, the names they use as text, and the version each struct declares.
// A blob loads only while its type has the hash it was saved with.
FQueryHash HashNessSchemaUntyped(Ness::FSplitStructId Id);

FString GetNessTypeNameUntyped(Ness::FDeclId Id);

template <typename T>
FQueryHash HashNessSchema()
{
	BindNessTypeOnce<T>();
	return HashNessSchemaUntyped(Ness::GetStructId<FNessIds, T>());
}

template <typename T>
FString GetNessTypeName()
{
	const Ness::FSplitStructId Id = Ness::GetStructId<FNessIds, T>();
	return GetNessTypeNameUntyped(Id.DeclId);
}

template <typename T>
TArray64<uint8> SaveNessBlob(const T& Value)
{
	BindNessTypeOnce<T>();
	return SaveNessBlobUntyped(&Value, Ness::GetStructId<FNessIds, T>());
}

template <typename T>
bool LoadNessBlob(FMemoryView Blob, T& OutValue)
{
	BindNessTypeOnce<T>();
	return LoadNessBlobUntyped(Blob, &OutValue, Ness::GetStructId<FNessIds, T>());
}
