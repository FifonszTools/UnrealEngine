// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Interface.h"

#include "VersePersistentVarWeakMapKey.generated.h"

// Interface for `persistent` `var` `weak_map` keys.  To implement a `persistent`
// `var` `weak_map` key, implement this interface and annotate the corresponding
// Verse type with `persistent` and `module_scoped_var_weak_map_key` in the
// `class` macro position, e.g. `class<persistent><module_scoped_var_weak_map_key>`.
UINTERFACE(MinimalAPI)
class UVersePersistentVarWeakMapKey : public UInterface
{
	GENERATED_BODY()
};

class IVersePersistentVarWeakMapKey
{
	GENERATED_BODY()

public:
	// @returns false if a Verse runtime error should be emitted when used to
	// access a `weak_map`.
	virtual bool IsValidWeakMapKey() const { return false; }
};

