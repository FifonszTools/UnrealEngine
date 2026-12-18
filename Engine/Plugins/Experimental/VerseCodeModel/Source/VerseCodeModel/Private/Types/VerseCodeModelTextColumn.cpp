// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Types/VerseCodeModelTextColumn.h"

#include "Containers/StringConv.h"
#include "Math/UnrealMathUtility.h"

namespace UE::VerseCodeModel
{

namespace Private
{
	/** The characters of Line starting at Index: one, or two for a surrogate pair. */
	static int32 GetCharacterLength(FStringView Line, int32 Index)
	{
		return StringConv::IsHighSurrogate(Line[Index]) && Index + 1 < Line.Len() && StringConv::IsLowSurrogate(Line[Index + 1]) ? 2 : 1;
	}

	/** The bytes UTF-8 takes for the character of Line starting at Index; an unpaired surrogate is encoded as three, as any code point of its range. */
	static int32 GetUtf8Length(FStringView Line, int32 Index)
	{
		const uint32 Code = static_cast<uint32>(Line[Index]);
		if (GetCharacterLength(Line, Index) == 2)
		{
			return 4;
		}
		if (Code < 0x80)
		{
			return 1;
		}
		if (Code < 0x800)
		{
			return 2;
		}
		if (Code < 0x10000)
		{
			return 3;
		}
		// A TCHAR wider than 16 bits holds a code point outside the basic plane whole.
		return 4;
	}
}

int32 Utf8ColumnToStringIndex(FStringView Line, int32 Utf8Column)
{
	int32 Index = 0;
	int32 Bytes = 0;
	while (Index < Line.Len())
	{
		const int32 CharacterBytes = Private::GetUtf8Length(Line, Index);
		if (Utf8Column < Bytes + CharacterBytes)
		{
			return Index;
		}
		Bytes += CharacterBytes;
		Index += Private::GetCharacterLength(Line, Index);
	}
	return Line.Len();
}

int32 StringIndexToUtf8Column(FStringView Line, int32 StringIndex)
{
	int32 Index = 0;
	int32 Bytes = 0;
	while (Index < Line.Len() && Index < StringIndex)
	{
		const int32 CharacterLength = Private::GetCharacterLength(Line, Index);
		// An index inside a surrogate pair names the pair.
		if (Index + CharacterLength > StringIndex)
		{
			break;
		}
		Bytes += Private::GetUtf8Length(Line, Index);
		Index += CharacterLength;
	}
	return Bytes;
}

void GatherLineSpans(const FVerseCodeModelTextRange& Range, TConstArrayView<FString> Lines, TArray<FVerseCodeModelLineSpan>& OutSpans)
{
	if (Lines.IsEmpty())
	{
		return;
	}

	const int32 LastLine = Lines.Num() - 1;
	if (Range.StartLine > LastLine)
	{
		// What the compiler reports past the text, an unexpected end say, is shown at its end.
		FVerseCodeModelTextRange AtEnd;
		AtEnd.StartLine = LastLine;
		AtEnd.EndLine = LastLine;
		AtEnd.StartColumn = StringIndexToUtf8Column(Lines[LastLine], Lines[LastLine].Len());
		AtEnd.EndColumn = AtEnd.StartColumn;
		GatherLineSpans(AtEnd, Lines, OutSpans);
		return;
	}

	const int32 StartLine = FMath::Max(Range.StartLine, 0);
	const int32 EndLine = FMath::Clamp(Range.EndLine, StartLine, LastLine);
	// A range clamped from past the last line ends with it.
	const bool bEndClamped = Range.EndLine > LastLine;

	const int32 FirstSpan = OutSpans.Num();
	for (int32 Line = StartLine; Line <= EndLine; ++Line)
	{
		const FString& Text = Lines[Line];
		FVerseCodeModelLineSpan& Span = OutSpans.AddDefaulted_GetRef();
		Span.Line = Line;
		Span.BeginIndex = Line == Range.StartLine ? Utf8ColumnToStringIndex(Text, Range.StartColumn) : 0;
		Span.EndIndex = Line == EndLine && !bEndClamped ? Utf8ColumnToStringIndex(Text, Range.EndColumn) : Text.Len();
		Span.EndIndex = FMath::Max(Span.EndIndex, Span.BeginIndex);
	}

	// A span that shows nothing on a line that has something is dropped, unless it is the only one: then it widens.
	for (int32 Index = OutSpans.Num() - 1; Index >= FirstSpan; --Index)
	{
		FVerseCodeModelLineSpan& Span = OutSpans[Index];
		if (Span.EndIndex > Span.BeginIndex || OutSpans.Num() - FirstSpan == 1)
		{
			continue;
		}
		OutSpans.RemoveAt(Index);
	}

	if (OutSpans.Num() - FirstSpan == 1)
	{
		FVerseCodeModelLineSpan& Span = OutSpans[FirstSpan];
		const int32 LineLength = Lines[Span.Line].Len();
		if (Span.EndIndex == Span.BeginIndex && LineLength > 0)
		{
			if (Span.BeginIndex < LineLength)
			{
				Span.EndIndex = Span.BeginIndex + Private::GetCharacterLength(Lines[Span.Line], Span.BeginIndex);
			}
			else
			{
				Span.EndIndex = LineLength;
				Span.BeginIndex = LineLength - 1;
				// The last character may be the second half of a surrogate pair.
				if (Span.BeginIndex > 0 && StringConv::IsLowSurrogate(Lines[Span.Line][Span.BeginIndex]) && StringConv::IsHighSurrogate(Lines[Span.Line][Span.BeginIndex - 1]))
				{
					--Span.BeginIndex;
				}
			}
		}
	}
}

} // namespace UE::VerseCodeModel
