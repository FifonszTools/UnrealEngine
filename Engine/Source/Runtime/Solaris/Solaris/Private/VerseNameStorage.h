// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Misc/IntrusiveUnsetOptionalState.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "VerseNameStorage.generated.h"

/**
 * The struct the compiler's `name` type is bound to: an FName and nothing else (VerseScriptReflection.cpp, storage types).
 * The compiler sees an opaque comparable struct; the backend sees through it, and gives a `name` an FNameProperty and
 * the runtime kind Name (VersePropertyGenerator.cpp, FRuntimeTypeName), so in a BPVerse build no generated property is
 * of this struct and a cooked game never imports it. It is native like the other storage structs all the same, and laid
 * out, compared and hashed exactly as its FName, with FName's intrusive unset optional state, so that anywhere it does
 * stand for a name as a struct (a value boxed before the kind is enabled, a diagnostic) it behaves as the name would.
 */
USTRUCT()
struct FVerseNameStorage
{
	GENERATED_BODY()

	UPROPERTY()
	FName Name;

	FVerseNameStorage() = default;

	explicit FVerseNameStorage(FName InName)
		: Name(InName)
	{
	}

	bool operator==(const FVerseNameStorage& Other) const
	{
		return Name == Other.Name;
	}

	friend uint32 GetTypeHash(const FVerseNameStorage& Storage)
	{
		return GetTypeHash(Storage.Name);
	}

	constexpr static bool bHasIntrusiveUnsetOptionalState = true;
	using IntrusiveUnsetOptionalStateType = FVerseNameStorage;

	explicit FVerseNameStorage(FIntrusiveUnsetOptionalState Unset)
		: Name(Unset)
	{
	}

	bool operator==(FIntrusiveUnsetOptionalState Unset) const
	{
		return Name == Unset;
	}
};

template <>
struct TStructOpsTypeTraits<FVerseNameStorage> : public TStructOpsTypeTraitsBase2<FVerseNameStorage>
{
	enum
	{
		WithIdenticalViaEquality = true,
		WithGetTypeHash = true,
		WithIntrusiveOptionalSafeForGC = true,
	};
};
