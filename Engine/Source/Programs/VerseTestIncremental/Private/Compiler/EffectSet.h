// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessCtti.h"

#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// As EEffect of the legacy compiler, in its order
enum class EVerseEffect : uint8
{
	Suspends,
	Decides,
	Diverges,
	Reads,
	Writes,
	Allocates,
	Dictates,
	NoRollback,
};
NESS_REFLECT_ENUM(, EVerseEffect, Suspends, Decides, Diverges, Reads, Writes, Allocates, Dictates, NoRollback);

inline constexpr int32 EVerseEffectNum = 8;

// The effect's name in the legacy compiler: "suspends", "no_rollback"
const char* ToString(EVerseEffect Effect);

// As SEffectSet of the legacy compiler: one flag per effect
struct FEffectSet
{
	static constexpr bool bUsesPackedSerializer = true;

	bool bSuspends = false;
	bool bDecides = false;
	bool bDiverges = false;
	bool bReads = false;
	bool bWrites = false;
	bool bAllocates = false;
	bool bDictates = false;
	bool bNoRollback = false;

	constexpr FEffectSet() = default;

	constexpr FEffectSet(EVerseEffect Effect)
		: bSuspends(Effect == EVerseEffect::Suspends)
		, bDecides(Effect == EVerseEffect::Decides)
		, bDiverges(Effect == EVerseEffect::Diverges)
		, bReads(Effect == EVerseEffect::Reads)
		, bWrites(Effect == EVerseEffect::Writes)
		, bAllocates(Effect == EVerseEffect::Allocates)
		, bDictates(Effect == EVerseEffect::Dictates)
		, bNoRollback(Effect == EVerseEffect::NoRollback)
	{
	}

	constexpr bool operator[](EVerseEffect Effect) const
	{
		switch (Effect)
		{
		case EVerseEffect::Suspends: return bSuspends;
		case EVerseEffect::Decides: return bDecides;
		case EVerseEffect::Diverges: return bDiverges;
		case EVerseEffect::Reads: return bReads;
		case EVerseEffect::Writes: return bWrites;
		case EVerseEffect::Allocates: return bAllocates;
		case EVerseEffect::Dictates: return bDictates;
		case EVerseEffect::NoRollback: return bNoRollback;
		}
		return false;
	}

	friend constexpr FEffectSet operator~(const FEffectSet& Operand)
	{
		FEffectSet Result;
		Result.bSuspends = !Operand.bSuspends;
		Result.bDecides = !Operand.bDecides;
		Result.bDiverges = !Operand.bDiverges;
		Result.bReads = !Operand.bReads;
		Result.bWrites = !Operand.bWrites;
		Result.bAllocates = !Operand.bAllocates;
		Result.bDictates = !Operand.bDictates;
		Result.bNoRollback = !Operand.bNoRollback;
		return Result;
	}

	friend constexpr FEffectSet operator|(const FEffectSet& Lhs, const FEffectSet& Rhs)
	{
		FEffectSet Result;
		Result.bSuspends = Lhs.bSuspends || Rhs.bSuspends;
		Result.bDecides = Lhs.bDecides || Rhs.bDecides;
		Result.bDiverges = Lhs.bDiverges || Rhs.bDiverges;
		Result.bReads = Lhs.bReads || Rhs.bReads;
		Result.bWrites = Lhs.bWrites || Rhs.bWrites;
		Result.bAllocates = Lhs.bAllocates || Rhs.bAllocates;
		Result.bDictates = Lhs.bDictates || Rhs.bDictates;
		Result.bNoRollback = Lhs.bNoRollback || Rhs.bNoRollback;
		return Result;
	}

	friend constexpr FEffectSet operator&(const FEffectSet& Lhs, const FEffectSet& Rhs)
	{
		FEffectSet Result;
		Result.bSuspends = Lhs.bSuspends && Rhs.bSuspends;
		Result.bDecides = Lhs.bDecides && Rhs.bDecides;
		Result.bDiverges = Lhs.bDiverges && Rhs.bDiverges;
		Result.bReads = Lhs.bReads && Rhs.bReads;
		Result.bWrites = Lhs.bWrites && Rhs.bWrites;
		Result.bAllocates = Lhs.bAllocates && Rhs.bAllocates;
		Result.bDictates = Lhs.bDictates && Rhs.bDictates;
		Result.bNoRollback = Lhs.bNoRollback && Rhs.bNoRollback;
		return Result;
	}

	FEffectSet& operator|=(const FEffectSet& Rhs) { return *this = *this | Rhs; }
	FEffectSet& operator&=(const FEffectSet& Rhs) { return *this = *this & Rhs; }

	friend constexpr bool operator==(const FEffectSet& Lhs, const FEffectSet& Rhs)
	{
		return Lhs.bSuspends == Rhs.bSuspends
			&& Lhs.bDecides == Rhs.bDecides
			&& Lhs.bDiverges == Rhs.bDiverges
			&& Lhs.bReads == Rhs.bReads
			&& Lhs.bWrites == Rhs.bWrites
			&& Lhs.bAllocates == Rhs.bAllocates
			&& Lhs.bDictates == Rhs.bDictates
			&& Lhs.bNoRollback == Rhs.bNoRollback;
	}

	friend constexpr bool operator!=(const FEffectSet& Lhs, const FEffectSet& Rhs) { return !(Lhs == Rhs); }

	constexpr bool HasAny(const FEffectSet& Rhs) const { return (*this & Rhs) != FEffectSet(); }
	constexpr bool HasAll(const FEffectSet& Rhs) const { return (*this & Rhs) == Rhs; }

	// How many effects are set
	constexpr int32 Num() const
	{
		return (bSuspends ? 1 : 0) + (bDecides ? 1 : 0) + (bDiverges ? 1 : 0) + (bReads ? 1 : 0) + (bWrites ? 1 : 0) + (bAllocates ? 1 : 0) + (bDictates ? 1 : 0) + (bNoRollback ? 1 : 0);
	}
};
NESS_REFLECT_STRUCT(, FEffectSet, void, bSuspends, bDecides, bDiverges, bReads, bWrites, bAllocates, bDictates, bNoRollback);

// The named effect sets, as namespace EffectSets of the legacy compiler.
// A query does not read them as constants: BuiltInTableQuery has them as its data and its output has them, as the program does.
struct FEffectSets
{
	static constexpr bool bUsesPackedSerializer = true;

	FEffectSet Bot;
	FEffectSet Top;

	FEffectSet Converges;
	FEffectSet Suspends;
	FEffectSet Computes;
	FEffectSet NoRollback;
	FEffectSet Decides;
	FEffectSet Dictates;
	FEffectSet Reads;
	FEffectSet Writes;
	FEffectSet Allocates;

	FEffectSet Transacts;
	FEffectSet VariesDeprecated;

	FEffectSet ClassAndInterfaceDefault;
	FEffectSet FunctionDefault;
	FEffectSet ParametricTypeDefault;
	FEffectSet ModuleDefault;
};
NESS_REFLECT_STRUCT(, FEffectSets, void, Bot, Top, Converges, Suspends, Computes, NoRollback, Decides, Dictates, Reads, Writes, Allocates, Transacts, VariesDeprecated,
	ClassAndInterfaceDefault, FunctionDefault, ParametricTypeDefault, ModuleDefault);

// From the constants of the legacy compiler, for a registration's AddData
FEffectSets MakeEffectSets();

// As "{decides|reads}": the effects that are set, in the order of EVerseEffect. "{}" if none is.
uLang::CUTF8String DumpEffectSet(const FEffectSet& Effects);
