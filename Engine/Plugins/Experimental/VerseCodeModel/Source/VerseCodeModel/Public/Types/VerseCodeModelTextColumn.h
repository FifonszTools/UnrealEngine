// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Api/VerseCodeModelSource.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"

/** A span of one line of a text, by string index as FString and Slate count: what an editor underlines or selects. */
struct FVerseCodeModelLineSpan
{
	/** Zero-based. */
	int32 Line = 0;

	int32 BeginIndex = 0;

	/** Exclusive. */
	int32 EndIndex = 0;
};

namespace UE::VerseCodeModel
{

/**
 * The index into Line, as FString and Slate count, of the character at Utf8Column: a byte offset into the UTF-8
 * encoding of Line, as the compiler counts columns. A column inside a character's bytes names that character; one at or
 * past the line's end gives Line's length, and a negative one 0.
 */
VERSECODEMODEL_API int32 Utf8ColumnToStringIndex(FStringView Line, int32 Utf8Column);

/** The inverse of Utf8ColumnToStringIndex: the UTF-8 byte offset of the character at StringIndex in Line, clamped to the line. */
VERSECODEMODEL_API int32 StringIndexToUtf8Column(FStringView Line, int32 StringIndex);

/**
 * The spans of Lines that Range names, one per line it covers, by string index. Range counts columns as the compiler
 * does, in UTF-8 bytes; Lines are the text the range is about, split at its line breaks. A range past the last line
 * is clamped to it. A range that names no character, because it is empty or starts at its line's end, widens to the
 * character before it, so that something can be shown; on an empty line it stays empty.
 */
VERSECODEMODEL_API void GatherLineSpans(const FVerseCodeModelTextRange& Range, TConstArrayView<FString> Lines, TArray<FVerseCodeModelLineSpan>& OutSpans);

} // namespace UE::VerseCodeModel
