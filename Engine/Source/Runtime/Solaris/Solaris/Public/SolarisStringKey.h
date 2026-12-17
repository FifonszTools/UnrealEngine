// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"

template <typename ValueType>
struct TSolarisMapCaseSensitiveStringKey : BaseKeyFuncs<TPair<FString, ValueType>, FString>
{
	using Super = BaseKeyFuncs<TPair<FString, ValueType>, FString>;

	static typename Super::KeyInitType	GetSetKey(typename Super::ElementInitType& Element) { return Element.Key; }
	static bool							Matches(typename Super::KeyInitType Left, typename Super::KeyInitType Right) { return FCString::Strcmp(*Left, *Right) == 0; }
	static uint32						GetKeyHash(typename Super::KeyInitType Key) { return FCrc::StrCrc32(*Key); }
};

template <typename ValueType, typename SetAllocator = FDefaultSetAllocator>
using TSolarisCaseSensitiveMap = TMap<FString, ValueType, SetAllocator, TSolarisMapCaseSensitiveStringKey<ValueType>>;
