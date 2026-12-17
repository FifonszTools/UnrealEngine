// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindEnum.h"
#include "NessBindStruct.h"
#include "NessDrainBinding.h"
#include "NessThreadCheck.h"
#include "NessUObjectDynamicIdsInternal.h"
#include "NessUObjectGlobals.h"
#include "Algo/Find.h"

namespace Ness::UE
{

static constexpr ELeafWidth WidthOfUnderlyingType(UEnum::EUnderlyingType Type)
{
	return static_cast<ELeafWidth>(static_cast<uint8>(Type) & 3);
}
static_assert(WidthOfUnderlyingType(UEnum::EUnderlyingType::int8)   == ELeafWidth::B8);
static_assert(WidthOfUnderlyingType(UEnum::EUnderlyingType::int16)  == ELeafWidth::B16);
static_assert(WidthOfUnderlyingType(UEnum::EUnderlyingType::int32)  == ELeafWidth::B32);
static_assert(WidthOfUnderlyingType(UEnum::EUnderlyingType::int64)  == ELeafWidth::B64);
static_assert(WidthOfUnderlyingType(UEnum::EUnderlyingType::uint8)  == ELeafWidth::B8);
static_assert(WidthOfUnderlyingType(UEnum::EUnderlyingType::uint16) == ELeafWidth::B16);
static_assert(WidthOfUnderlyingType(UEnum::EUnderlyingType::uint32) == ELeafWidth::B32);
static_assert(WidthOfUnderlyingType(UEnum::EUnderlyingType::uint64) == ELeafWidth::B64);

ELeafWidth WidthOfEnum(const UEnum* Enum)
{
	const UEnum::EUnderlyingType Type = Enum->GetUnderlyingType();
	checkf(Type <= UEnum::EUnderlyingType::uint64, TEXT("Enum '%s' has an invalid underlying type %u"), *Enum->GetPathName(), static_cast<uint32>(Type));
	return WidthOfUnderlyingType(Type);
}

////////////////////////////////////////////////////////////////////////////////////////////////

template<const std::string_view& Suffix>
static bool EndsWithDelimitedSuffix(FName EnumName, FName ValueName)
{
	if (ValueName.GetNumber() != NAME_NO_NUMBER_INTERNAL)
	{
		return false;
	}

	// All type names and enum constants are ASCII
	ANSICHAR Buffer[NAME_SIZE];
	ValueName.GetComparisonNameEntry()->GetAnsiName(Buffer);
	FAnsiStringView Value(Buffer);
	if (Value.Len() >= Suffix.size() + 2 && Value.EndsWith(ToAnsiView(Suffix)))
	{
		// Todo: Check EnumName too, maybe based on ECppForm
		char Delimiter = Value[Value.Len() - Suffix.size() - 1];
		return Delimiter == ':' || Delimiter == '_';
	}
	return false;
}

static bool DenyMaxValue(FName Enum)
{
	static const FName AllowsMax[] = {
		"ESlateBrushMirrorType",
		"EFortFeedbackAddressee",
		"ECameraFocusMethod",
		"EEdGraphPinDirection" };
	return !Algo::Find(AllowsMax, Enum);
}

static bool FitsInWidth(int64 Value, ELeafWidth Width)
{
	const uint32 Bits = 8u << (uint32)Width;
	const uint32 Shift = 64 - Bits;
	// The upper bits beyond the width are expected to be all zero (unsigned)
	// or the Value should survive a truncation + sign-extension roundtrip
	return (Value >> Bits) == 0 || Value == (static_cast<int64>(static_cast<uint64>(Value) << Shift) >> Shift);
}

////////////////////////////////////////////////////////////////////////////////////////////////

void DropEnum(const UEnum* Enum)
{
	DropTypes({}, MakeArrayView(&Enum, 1));
}

FEnumId DeclareEnum(const UEnum* Enum)
{
	const FEnumId Id = GIds.Indexer.IndexEnum(IndexType(Enum));
	DeclareEnum(Id, Enum);
	return Id;
}

void DeclareNewEnums(TConstArrayView<const UEnum*> NewEnums)
{
	NESS_ASSERT_WRITING();

	for (const UEnum* Enum : NewEnums)
	{
		DeclareEnum(Enum);
	}
}

// Drop declarations that have gone stale due to renames of data defined enums.
// Owner is the current registred owner of the requested id.
// See DropStaleBindings for UStruct.
static void DropStaleDeclarations(const UEnum* Enum, const UEnum* Owner)
{
	if (Enum->IsNative())
	{
		// Native enums are never renamed and they never have duplicated declarations
		check(!Owner);
		checkSlow(!FindDynamicEnum(Enum));
		return;
	}

	check(Owner != Enum);

	// Retirement rename: a replaced enum was renamed away from this name but still holds its id, no-op if Owner is null
	// Normal rename: this enum was renamed or moved but may still hold the id of its old name, no-op if undeclared
	const UEnum* Enums[] = { Owner, Enum };
	DropTypes({}, Enums);
}

bool DeclareEnum(FEnumId Id, const UEnum* Enum)
{
	const UEnum* Owner = FindDynamicEnumOwner(Id);
	if (Owner == Enum)
	{
		return false; // Already declared as exactly this enum
	}

	DropStaleDeclarations(Enum, Owner);
	checkSlow(!GUE.Enums.Find(Id));

	EEnumMode Mode = Enum->HasAnyEnumFlags(EEnumFlags::Flags) ? EEnumMode::Flag : EEnumMode::Flat;

	// Skip _MAX and _All enumerators
	FName EnumName = Enum->GetFName();
	int32 Num = Enum->NumEnums();
	if (Num > 0 && DenyMaxValue(EnumName))
	{
		static constexpr std::string_view Max = "MAX";
		static constexpr std::string_view All = "All";
		Num -= EndsWithDelimitedSuffix<Max>(EnumName, Enum->GetNameByIndex(Num - 1));
		Num -= Num > 0 && Mode == EEnumMode::Flag &&
				EndsWithDelimitedSuffix<All>(EnumName, Enum->GetNameByIndex(Num - 1));
	}

	const ELeafWidth Width = WidthOfEnum(Enum);
	const uint64 ValueMasks[4] = { uint8(~0), uint16(~0), uint32(~0), ~uint64(0) };
	const uint64 ValueMask = ValueMasks[(uint8)Width];
	TArray<FEnumerator, TInlineAllocator<64>> Enumerators;
	for (int32 Idx = 0; Idx < Num; ++Idx)
	{
		FName ValueName = Enum->GetNameByIndex(Idx);
		int64 Value = Enum->GetValueByIndex(Idx);
		Enumerators.Emplace(GIds.Indexer.MakeName(ValueName), static_cast<uint64>(Value) & ValueMask);
		checkf(FitsInWidth(Value, Width), TEXT("Enumerator constant %s=%llx doesn't fit in declared width"),
			*ValueName.ToString(), Value);
	}

#if WITH_METADATA
	// IsMax() classifies more names as "max" than Enum->ContainsExistingMax()
	checkSlow(Enumerators.Num() == Num || Enum->ContainsExistingMax() || Enum->HasMetaData(TEXT("Hidden"), Num));
#endif

	FType Type = IndexType(Enum);
	GUE.Enums.Declare(Id, Type, Mode, Width, Enumerators, EEnumAliases::Strip);
	AddDynamicEnum(Enum, Id);
	NoteSchemaBound();
	return true;
}

} // namespace Ness::UE
