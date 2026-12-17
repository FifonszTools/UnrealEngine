// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Templates/FunctionFwd.h"

#include "uLang/Common/Text/UTF8String.h"

// Whether Legacy and Queries, two texts of a dump, are the same but for types: wherever they differ, IsExpected accepts
// the term of each side the difference is in, or the terms around those, which then are not compared further. A term is
// a name and the bracket after it, "Int(0..0)". QueriesStart: where the term of Queries starts in it.
bool IsSameButForTypes(const FString& Legacy, const FString& Queries, TFunctionRef<bool(const FString& LegacyType, const FString& QueriesType, int32 QueriesStart)> IsExpected);

// Whether First and Second, the dumps of two types, differ, and only where each has an instance of one parametric type
// with other arguments
bool IsSameButForInstances(const uLang::CUTF8String& First, const uLang::CUTF8String& Second);

// The type aliases of the source that Text, a text of a dump, names inside a weak map, "Map(.., weak)"
void AddWeakMapAliases(const uLang::CUTF8String& Text, TArray<FString>& OutAliases);

// Whether Legacy and Queries, two texts of a dump, differ, and only where Legacy has the type of a type alias of the
// source that Queries has there, `T` for "Alias(a, T)": inside a weak map of Queries, or of an alias of Aliases
bool IsSameButForWeakMapAliases(const uLang::CUTF8String& Legacy, const uLang::CUTF8String& Queries, const TArray<FString>& Aliases);
