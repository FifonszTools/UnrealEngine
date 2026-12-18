// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"

namespace UE::VerseCodeModel::Private
{

/** A Verse path owns its text, which TMap::GetAllocatedSize does not see. */
inline SIZE_T GetVersePathAllocatedSize(const UE::Core::FVersePath& Path)
{
	return Path.ToString().GetAllocatedSize();
}

/** The map's table plus the text of every key. Values are not followed. */
template <typename ValueType>
SIZE_T GetVersePathKeyedAllocatedSize(const TMap<UE::Core::FVersePath, ValueType>& Map)
{
	SIZE_T Size = Map.GetAllocatedSize();
	for (const TPair<UE::Core::FVersePath, ValueType>& Pair : Map)
	{
		Size += GetVersePathAllocatedSize(Pair.Key);
	}

	return Size;
}

/** The map's table plus its lists. The paths the ids name are not followed. */
inline SIZE_T GetPathIdListsAllocatedSize(const TMap<int32, TArray<int32>>& Map)
{
	SIZE_T Size = Map.GetAllocatedSize();
	for (const TPair<int32, TArray<int32>>& Pair : Map)
	{
		Size += Pair.Value.GetAllocatedSize();
	}

	return Size;
}

} // namespace UE::VerseCodeModel::Private
