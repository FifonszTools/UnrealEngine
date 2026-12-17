// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Algo/Compare.h"
#include "Containers/Set.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "HAL/UnrealMemory.h"
#include "Misc/Char.h"
#include "Misc/Crc.h"

namespace UE::ToolsetRegistry
{
	struct FCaseSensitiveToolNameKeyFuncs : DefaultKeyFuncs<FString>
	{
		static bool Matches(const FString& First, const FString& Second)
		{
			// Match all characters so an embedded null cannot make distinct names equal.
			return First.Len() == Second.Len() && FMemory::Memcmp(*First, *Second, First.Len() * sizeof(TCHAR)) == 0;
		}

		static uint32 GetKeyHash(const FString& Name)
		{
			return FCrc::StrCrc32Len(*Name, Name.Len());
		}
	};

	struct FCaseInsensitiveToolNameKeyFuncs : DefaultKeyFuncs<FString>
	{
		static bool Matches(const FString& First, const FString& Second)
		{
			return Algo::CompareBy(MakeStringView(First), MakeStringView(Second), [](TCHAR Character) { return FChar::ToUpper(Character); });
		}
	};
}
