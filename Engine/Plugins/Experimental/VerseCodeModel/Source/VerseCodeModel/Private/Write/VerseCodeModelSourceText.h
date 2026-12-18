// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"

#include "uLang/Common/Text/TextRange.h"

namespace UE::VerseCodeModel
{

/** A half-open span of FSourceText's characters. */
struct FSourceSpan
{
	int32 Begin = INDEX_NONE;

	int32 End = INDEX_NONE;

	bool IsValid() const
	{
		return Begin != INDEX_NONE && Begin <= End;
	}

	int32 Len() const
	{
		return End - Begin;
	}
};

/**
 * The text a syntax tree was parsed from, addressed the way the tree's nodes address it: a zero-based row and a
 * column counted in UTF-8 bytes, where a row ends at LF, CRLF or a lone CR, as the Verse parser counts them.
 */
class FSourceText
{
public:
	explicit FSourceText(FString InText);

	const FString& GetText() const
	{
		return Text;
	}

	int32 Len() const
	{
		return Text.Len();
	}

	int32 GetLineNum() const
	{
		return LineStarts.Num();
	}

	/** The character a position names; INDEX_NONE for a position the text does not have. */
	int32 ToOffset(const uLang::STextPosition& Position) const;

	/** The characters a range names; invalid for a range the text does not have. */
	FSourceSpan ToSpan(const uLang::STextRange& Range) const;

	FStringView View(const FSourceSpan& Span) const
	{
		return FStringView(*Text + Span.Begin, Span.Len());
	}

	int32 GetLineIndex(int32 Offset) const;

	int32 GetLineStart(int32 LineIndex) const
	{
		return LineStarts[LineIndex];
	}

	/** Where the line's own characters end, before its line break. */
	int32 GetLineContentEnd(int32 LineIndex) const;

	/** Where the next line starts, or the text's end for the last line. */
	int32 GetLineEnd(int32 LineIndex) const
	{
		return LineIndex + 1 < LineStarts.Num() ? LineStarts[LineIndex + 1] : Text.Len();
	}

	/** The spaces and tabs the line starts with. */
	FStringView GetLineIndent(int32 LineIndex) const;

	/** Whether the line holds nothing but spaces and tabs. */
	bool IsLineBlank(int32 LineIndex) const;

	/** The line break a line written beside LineIndex takes: that line's own, the one before it for the last line, LF for a text of one line. */
	FStringView GetLineBreak(int32 LineIndex) const;

private:
	FString Text;

	TArray<int32> LineStarts;
};

} // namespace UE::VerseCodeModel
