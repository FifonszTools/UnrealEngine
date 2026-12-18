// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Write/VerseCodeModelSourceText.h"

#include "Algo/BinarySearch.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/UnrealTemplate.h"

namespace UE::VerseCodeModel
{

static bool IsIndentChar(TCHAR Char)
{
	return Char == TEXT(' ') || Char == TEXT('\t');
}

FSourceText::FSourceText(FString InText)
	: Text(MoveTemp(InText))
{
	LineStarts.Add(0);

	const int32 TextLen = Text.Len();
	for (int32 Index = 0; Index < TextLen; ++Index)
	{
		const TCHAR Char = Text[Index];
		if (Char == TEXT('\r'))
		{
			if (Index + 1 < TextLen && Text[Index + 1] == TEXT('\n'))
			{
				++Index;
			}

			LineStarts.Add(Index + 1);
		}
		else if (Char == TEXT('\n'))
		{
			LineStarts.Add(Index + 1);
		}
	}
}

int32 FSourceText::ToOffset(const uLang::STextPosition& Position) const
{
	if (Position.IsInvalid() || !LineStarts.IsValidIndex(static_cast<int32>(Position._Row)))
	{
		return INDEX_NONE;
	}

	const int32 LineIndex = static_cast<int32>(Position._Row);
	const int32 LineEnd = GetLineEnd(LineIndex);

	int32 Offset = LineStarts[LineIndex];
	uint32 ByteColumn = 0;
	while (ByteColumn < Position._Column)
	{
		if (Offset >= LineEnd)
		{
			return INDEX_NONE;
		}

		const TCHAR Char = Text[Offset];
		if (Char < 0x80)
		{
			ByteColumn += 1;
			Offset += 1;
		}
		else if (Char < 0x800)
		{
			ByteColumn += 2;
			Offset += 1;
		}
		else if (Char >= 0xD800 && Char <= 0xDBFF && Offset + 1 < LineEnd && Text[Offset + 1] >= 0xDC00 && Text[Offset + 1] <= 0xDFFF)
		{
			ByteColumn += 4;
			Offset += 2;
		}
		else
		{
			ByteColumn += 3;
			Offset += 1;
		}
	}

	return ByteColumn == Position._Column ? Offset : INDEX_NONE;
}

FSourceSpan FSourceText::ToSpan(const uLang::STextRange& Range) const
{
	FSourceSpan Span;
	if (Range.IsInvalid() || Range.GetEnd().IsInvalid() || !Range.IsOrdered())
	{
		return Span;
	}

	const int32 Begin = ToOffset(Range.GetBegin());
	const int32 End = ToOffset(Range.GetEnd());
	if (Begin != INDEX_NONE && End != INDEX_NONE)
	{
		Span.Begin = Begin;
		Span.End = End;
	}

	return Span;
}

int32 FSourceText::GetLineIndex(int32 Offset) const
{
	return Algo::UpperBound(LineStarts, Offset) - 1;
}

int32 FSourceText::GetLineContentEnd(int32 LineIndex) const
{
	int32 End = GetLineEnd(LineIndex);
	const int32 Start = LineStarts[LineIndex];
	if (LineIndex + 1 < LineStarts.Num())
	{
		if (End > Start && Text[End - 1] == TEXT('\n'))
		{
			--End;
		}

		if (End > Start && Text[End - 1] == TEXT('\r'))
		{
			--End;
		}
	}

	return End;
}

FStringView FSourceText::GetLineIndent(int32 LineIndex) const
{
	const int32 Start = LineStarts[LineIndex];
	const int32 ContentEnd = GetLineContentEnd(LineIndex);

	int32 End = Start;
	while (End < ContentEnd && IsIndentChar(Text[End]))
	{
		++End;
	}

	return FStringView(*Text + Start, End - Start);
}

bool FSourceText::IsLineBlank(int32 LineIndex) const
{
	return LineStarts[LineIndex] + GetLineIndent(LineIndex).Len() == GetLineContentEnd(LineIndex);
}

FStringView FSourceText::GetLineBreak(int32 LineIndex) const
{
	for (int32 Line = FMath::Min(LineIndex, LineStarts.Num() - 2); Line >= 0; --Line)
	{
		const int32 ContentEnd = GetLineContentEnd(Line);
		if (LineStarts[Line + 1] > ContentEnd)
		{
			return FStringView(*Text + ContentEnd, LineStarts[Line + 1] - ContentEnd);
		}
	}

	return TEXTVIEW("\n");
}

} // namespace UE::VerseCodeModel
