// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"
#include "Templates/TypeHash.h"

// Where the execution record of a query is in the FQueryRecordTable of its session. Not valid until a table gives one: no query.
struct FQueryIndex
{
	bool IsValid() const { return Value != 0; }

	bool operator==(const FQueryIndex& Other) const { return Value == Other.Value; }
	bool operator!=(const FQueryIndex& Other) const { return Value != Other.Value; }

	friend uint32 GetTypeHash(const FQueryIndex& Index) { return ::GetTypeHash(Index.Value); }

	uint32 Value = 0;
};
