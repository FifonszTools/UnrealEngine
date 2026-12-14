// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"

namespace UE::Core::Private
{

/**
 * Parses the KEY=VALUE lines of an os-release(5) style file, with shell-style quoting and escaping.
 * Variable expansion is not supported. Malformed lines, including line continuations and concatenated quoted strings, are skipped.
 */
TMap<FString, FString> ParseOsReleaseLines(TConstArrayView<FString> Lines);

} // namespace UE::Core::Private
