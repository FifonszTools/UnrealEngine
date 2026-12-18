// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "UObject/ObjectMacros.h"

#include <initializer_list>

#include "VerseCodeModelEffect.generated.h"

#define UE_API VERSECODEMODEL_API

/** An effect specifier a declaration may state, `<transacts>`: what running it may do. */
UENUM(BlueprintType)
enum class EVerseCodeModelEffect : uint8
{
	/** Referentially transparent: reads and writes nothing. */
	Computes,
	/** Reads, writes and allocates, all rolled back on failure. */
	Transacts,
	/** Reads mutable state. */
	Reads,
	/** Writes mutable state. */
	Writes,
	/** Makes a unique or mutable object. */
	Allocates,
	/** May fail. Not allowed on a class. */
	Decides,
	/** May take time. Not allowed on a class. */
	Suspends,
	/** May be constructed where code predicts. The compiler lets user code state it on a struct only. */
	Predicts,

	/** Not an effect. Anything that has to handle every effect counts against this. */
	Count UMETA(Hidden)
};

/** The word the source spells the effect with: `transacts` for Transacts. */
UE_API const TCHAR* LexToString(EVerseCodeModelEffect Effect);

/**
 * The effect specifiers a declaration states: `class<transacts>` is Transacts alone, not the effects the compiler
 * expands it to. The order the source writes them in is not kept.
 */
struct FVerseCodeModelEffectSet
{
	FVerseCodeModelEffectSet() = default;

	UE_API FVerseCodeModelEffectSet(std::initializer_list<EVerseCodeModelEffect> InEffects);

	UE_API explicit FVerseCodeModelEffectSet(const TArray<EVerseCodeModelEffect>& InEffects);

	bool Has(EVerseCodeModelEffect Effect) const { return Effects.Contains(Effect); }

	/** Does nothing for an effect already there, or for Count. */
	UE_API void Add(EVerseCodeModelEffect Effect);

	void Remove(EVerseCodeModelEffect Effect) { Effects.Remove(Effect); }

	bool IsEmpty() const { return Effects.IsEmpty(); }

	/** The effects in enumerator order, whatever order they were added in. */
	const TArray<EVerseCodeModelEffect>& ToArray() const { return Effects; }

	/** The specifiers as source spells them, `<reads><writes>`; empty for no effect. */
	UE_API FString ToText() const;

	bool operator==(const FVerseCodeModelEffectSet&) const = default;

private:
	/** Each effect once, in enumerator order, so that equal sets hold equal arrays. */
	TArray<EVerseCodeModelEffect> Effects;
};

#undef UE_API
