// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Internationalization/Text.h"
#include "Misc/IntrusiveUnsetOptionalState.h"
#include "UObject/Class.h"
#include "UObject/ObjectMacros.h"

#include "VerseTextStorage.generated.h"

/**
 * The storage of a Verse `text`: an FText and nothing else, so an FText field, parameter, return value or container
 * element is one of these in place (VerseScriptReflection.cpp, storage types). A native struct rather than a transient
 * one because it has to carry FText's intrusive unset optional state: the array and map thunks lay an optional result out
 * by the UE element property, and `?text` must agree with a TOptional<FText>.
 */
USTRUCT()
struct FVerseTextStorage
{
	GENERATED_BODY()

	UPROPERTY()
	FText Value;

	FVerseTextStorage() = default;

	constexpr static bool bHasIntrusiveUnsetOptionalState = true;
	using IntrusiveUnsetOptionalStateType = FVerseTextStorage;

	explicit FVerseTextStorage(FIntrusiveUnsetOptionalState Unset)
		: Value(Unset)
	{
	}

	bool operator==(FIntrusiveUnsetOptionalState Unset) const
	{
		return Value == Unset;
	}
};

template <>
struct TStructOpsTypeTraits<FVerseTextStorage> : public TStructOpsTypeTraitsBase2<FVerseTextStorage>
{
	enum
	{
		WithIntrusiveOptionalSafeForGC = true,
	};
};
