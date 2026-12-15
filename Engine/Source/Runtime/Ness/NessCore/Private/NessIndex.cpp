// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessIndex.h"
#include "NessIdSet.inl"
#include "Async/UniqueLock.h"
#include "Hash/xxhash.h"

namespace Ness
{

template class TIdSet<FNestedScope>;
template class TIdSet<FParametricEntry>;
template class TIdSet<FType>;

//////////////////////////////////////////////////////////////////////////

FIndexDataBase::~FIndexDataBase()
{
	for (std::atomic<void*>& Page : Pages)
	{
		FMemory::Free(Page.load(std::memory_order_relaxed));
	}
}

void* FIndexDataBase::Reserve(uint32 Index, SIZE_T ItemSize, uint32 ItemAlignment)
{
	uint32 Biased = Index + (1u << FirstShift);
	uint32 Log = FMath::FloorLog2(Biased);
	checkf(Log - FirstShift < MaxPages, TEXT("Out of index data pages"));

	std::atomic<void*>& Page = Pages[Log - FirstShift];
	if (Page.load(std::memory_order_relaxed) == nullptr)
	{
		Page.store(FMemory::Malloc(ItemSize << Log, ItemAlignment), std::memory_order_release);
	}

	return Address(Index, ItemSize);
}

void* FIndexDataBase::Address(uint32 Index, SIZE_T ItemSize) const
{
	uint32 Biased = Index + (1u << FirstShift);
	uint32 Log = FMath::FloorLog2(Biased);
	void* Page = Pages[Log - FirstShift].load(std::memory_order_acquire);
	return static_cast<uint8*>(Page) + (Biased - (1u << Log)) * ItemSize;
}

//////////////////////////////////////////////////////////////////////////

FIndexTable* FIndexTable::Allocate(FIndexTable* Retiree, uint32 Num)
{
	static constexpr uint32 MinSlots = 256;
	uint32 NumSlots = Retiree ? Retiree->NumSlots * 2 : MinSlots;
	checkf(NumSlots >= (Num + 1) * 2, TEXT("Table growth overflow"));

	SIZE_T AllocSize = offsetof(FIndexTable, Slots) + NumSlots * sizeof(std::atomic<uint32>);
	FIndexTable* New = static_cast<FIndexTable*>(FMemory::Malloc(AllocSize, alignof(FIndexTable)));
	FMemory::Memset(New, 0xFF, AllocSize); // Every slot is EmptySlot
	New->Retired = Retiree;
	New->NumSlots = NumSlots;
	return New;
}

void FIndexTable::FreeChain(FIndexTable* Table)
{
	while (Table)
	{
		FIndexTable* Next = Table->Retired;
		FMemory::Free(Table);
		Table = Next;
	}
}

//////////////////////////////////////////////////////////////////////////

FNestedScopeId FNestedScopeIndexer::Index(FNestedScope Scope)
{
	return { Scopes.FindOrAdd(Scope) };
}

FNestedScope FNestedScopeIndexer::Resolve(FNestedScopeId Id) const
{
	return Scopes.Resolve(Id.Idx);
}

//////////////////////////////////////////////////////////////////////////

FParametricTypeView::FParametricTypeView(FConcreteTypenameId InName, TConstArrayView<FType> Params)
: FParametricTypeView(InName, IntCastChecked<uint8>(Params.Num()), Params.GetData())
{}

namespace ParametricTypeHash
{

static uint32 Calculate(FOptionalConcreteTypenameId Name, TConstArrayView<FType> Parameters)
{
	uint64 ParametersHash = FXxHash64::HashBuffer(Parameters.GetData(), sizeof(FType) * Parameters.Num()).Hash;
	return HashCombineFast(GetTypeHash(Name), static_cast<uint32>(ParametersHash));
}

}

uint32 GetTypeHash(const FParametricEntry& Rhs)
{
	return Rhs.Hash;
}

bool FParametricEntry::operator == (const FParametricEntry& Rhs) const
{
	if ((Name != Rhs.Name) || (Num != Rhs.Num))
	{
		return false;
	}

	return FMemory::Memcmp(Ptr, Rhs.Ptr, Num * sizeof(FType)) == 0;
}

FParametricTypeIndexer::FParametricTypeIndexer() = default;

FParametricTypeIndexer::~FParametricTypeIndexer()
{
	for (uint32 Idx = 0, Num = Types.Num(); Idx < Num; ++Idx)
	{
		FMemory::Free(const_cast<FType*>(Types.Resolve(Idx).Ptr));
	}
}

FParametricTypeId FParametricTypeIndexer::Index(FParametricTypeView View)
{
	using namespace ParametricTypeHash;

	FParametricEntry Entry = {
		.Hash = Calculate(View.Name, MakeArrayView(View.Parameters, View.NumParameters)),
		.Name = View.Name,
		.Num = View.NumParameters,
		.Ptr = View.Parameters,
	};

	uint32 Index = Types.Find(Entry);
	if (Index == Types.None)
	{
		// Add an owned copy of the parameters that lives as long as the indexer
		SIZE_T Size = View.NumParameters * sizeof(FType);
		FType* Owned = static_cast<FType*>(FMemory::Malloc(Size, alignof(FType)));
		FMemory::Memcpy(Owned, View.Parameters, Size);
		Entry.Ptr = Owned;

		Index = Types.FindOrAdd(Entry);
		if (Types.Resolve(Index).Ptr != Owned)
		{
			// Another thread added the same type first
			FMemory::Free(Owned);
		}
	}

	return { View.NumParameters, Index };
}

FParametricTypeView FParametricTypeIndexer::Resolve(FParametricTypeId Id) const
{
	const FParametricEntry& Entry = Types.Resolve(Id.Idx);
	check(Id.NumParameters == Entry.Num);
	return { Entry.Name, uint8(Entry.Num), Entry.Ptr };
}

//////////////////////////////////////////////////////////////////////////

FIdIndexerBase::FIdIndexerBase() = default;
FIdIndexerBase::~FIdIndexerBase() = default;

FScopeId FIdIndexerBase::NestFlatScope(FScopeId Outer, FFlatScopeId Inner)
{
	check(Outer);
	return FScopeId(NestedScopes.Index(Outer, Inner));
}

FScopeId FIdIndexerBase::NestReversedScopes(TConstArrayView<FFlatScopeId> Inners)
{
	FScopeId Out = NoId;
	for (FFlatScopeId Inner : ReverseIterate(Inners))
	{
		Out = Out ? NestFlatScope(Out, Inner) : FScopeId(Inner);
	}

	return Out;
}

FParametricTypeId FIdIndexerBase::MakeParametricTypeId(FOptionalConcreteTypenameId Name, TConstArrayView<FType> Params)
{
	return ParametricTypes.Index({Name, IntCastChecked<uint8>(Params.Num()), Params.GetData()});
}

FType FIdIndexerBase::MakeParametricType(FType Type, TConstArrayView<FType> Params)
{
	return {Type.Scope, FTypenameId(MakeParametricTypeId(Type.Name.AsConcrete(), Params))};
}

FType FIdIndexerBase::MakeAnonymousParametricType(TConstArrayView<FType> Params)
{
	return { NoId, FTypenameId(MakeParametricTypeId(NoId, Params)) };
}

FEnumId FIdIndexerBase::IndexEnum(FType Type)
{
	checkfSlow(!Structs.Contains(Type), TEXT("Type collision: '%s' is already indexed as a struct and can't be indexed as an enum too"), *FDebugIds(*this).Print(Type));
	return { Enums.FindOrAdd(Type) };
}

FStructId FIdIndexerBase::IndexStruct(FType Type)
{
	checkfSlow(!Enums.Contains(Type), TEXT("Type collision: '%s' is already indexed as an enum and can't be indexed as a struct too"), *FDebugIds(*this).Print(Type));
	return { Structs.FindOrAdd(Type) };
}

FType FIdIndexerBase::Resolve(FEnumId Id) const
{
	check(Id.Idx < Enums.Num());
	return Enums.Resolve(Id.Idx);
}

FType FIdIndexerBase::Resolve(FStructId Id) const
{
	check(Id.Idx < Structs.Num());
	return Structs.Resolve(Id.Idx);
}

FNameId FIdIndexerBase::IndexDecimal(uint64 N)
{
	static constexpr uint32 MaxDigits = 20;
	char Digits[MaxDigits];
	char* DigIt = Digits + MaxDigits;
	do
	{
		*--DigIt = static_cast<char>('0' + (N % 10));
	} while (N /= 10);

	return IndexLiteral(FAnsiStringView(DigIt, static_cast<int32>(Digits + MaxDigits - DigIt)));
}

struct FLiteralIndexerBase::FNumerals
{
	FNumerals*	Retired;
	uint32		Num;
	FMemberId	Ids[0]; // FMemberId of "0", "1", "2", ..
};

FLiteralIndexerBase::FLiteralIndexerBase() = default;

FLiteralIndexerBase::~FLiteralIndexerBase()
{
	for (FNumerals* It = Numerals.load(std::memory_order_relaxed); It;)
	{
		FNumerals* Next = It->Retired;
		FMemory::Free(It);
		It = Next;
	}
}

FMemberId FLiteralIndexerBase::IndexMemberNumeral(uint16 Numeral)
{
	return IndexMemberNumerals(uint32(Numeral) + 1)[Numeral];
}

FNumeralSequence FLiteralIndexerBase::IndexMemberNumerals(uint32 N)
{
	check(N <= MaxNumerals);

	const FNumerals* Current = Numerals.load(std::memory_order_acquire);
	if (!Current || Current->Num < N)
	{
		Current = GrowNumerals(N);
	}

	return MakeArrayView(Current->Ids, N);
}

FLiteralIndexerBase::FNumerals* FLiteralIndexerBase::GrowNumerals(uint32 N)
{
	static constexpr uint32 MinNumerals = 256;
	static constexpr uint32 GrowthFactor = 4;

	::UE::TUniqueLock Lock(NumeralsLock);

	// Someone else might have grown the numerals
	FNumerals* Current = Numerals.load(std::memory_order_relaxed);
	uint32 OldNum = Current ? Current->Num : 0;
	if (Current && OldNum >= N)
	{
		return Current;
	}

	uint32 NewNum = Current ? OldNum * GrowthFactor : MinNumerals;
	while (NewNum < N)
	{
		NewNum *= GrowthFactor;
	}
	check(NewNum <= MaxNumerals);

	SIZE_T AllocSize = offsetof(FNumerals, Ids) + NewNum * sizeof(FMemberId);
	FNumerals* New = static_cast<FNumerals*>(FMemory::Malloc(AllocSize, alignof(FNumerals)));
	New->Retired = Current;
	New->Num = NewNum;
	if (Current)
	{
		FMemory::Memcpy(New->Ids, Current->Ids, OldNum * sizeof(FMemberId));
	}

	for (uint32 Numeral = OldNum; Numeral < NewNum; ++Numeral)
	{
		New->Ids[Numeral] = { IndexDecimal(Numeral) };
	}

	// Publish once every numeral is indexed
	Numerals.store(New, std::memory_order_release);
	return New;
}
} // namespace Ness