// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"
#include "Templates/TypeHash.h"

// Where the entry of a handle is in the FHandleTable of its session. Not valid until a table gives one: no handle.
struct FHandleIndex
{
	bool IsValid() const { return Value != 0; }

	bool operator==(const FHandleIndex& Other) const { return Value == Other.Value; }
	bool operator!=(const FHandleIndex& Other) const { return Value != Other.Value; }

	friend uint32 GetTypeHash(const FHandleIndex& Index) { return ::GetTypeHash(Index.Value); }

	uint32 Value = 0;
};
