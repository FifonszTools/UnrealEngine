// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GenericPlatform/OsReleaseParser.h"

#include "Containers/StringView.h"
#include "Misc/Char.h"
#include "Misc/Optional.h"

namespace UE::Core::Private
{

/**
 * Decodes the quoting and escapes of an os-release value, which may have leading and trailing whitespace.
 * Returns an unset optional if the value is malformed.
 */
static TOptional<FString> DecodeOsReleaseValue(FStringView RawValue)
{
	// After a closing quote, only whitespace may follow, optionally ending in a # comment.
	auto IsEndOfValue = [](FStringView Rest)
	{
		const FStringView Trimmed = Rest.TrimStart();
		return Trimmed.IsEmpty() || (Trimmed.StartsWith(TEXT('#')) && Trimmed.Len() < Rest.Len());
	};

	if (IsEndOfValue(RawValue))
	{
		return FString();
	}
	RawValue = RawValue.TrimStart();

	if (RawValue.StartsWith(TEXT('\'')))
	{
		// Nothing can be escaped inside single quotes, so the next ' closes the value.
		int32 CloseIndex = INDEX_NONE;
		const FStringView Quoted = RawValue.RightChop(1);
		if (!Quoted.FindChar(TEXT('\''), CloseIndex) || !IsEndOfValue(Quoted.RightChop(CloseIndex + 1)))
		{
			return NullOpt;
		}
		return FString(Quoted.Left(CloseIndex));
	}

	const bool bDoubleQuoted = RawValue.StartsWith(TEXT('"'));
	FString Value;
	Value.Reserve(RawValue.Len());
	// Length of an unquoted value without its trailing whitespace, which is kept only if escaped.
	int32 TrimmedLen = 0;
	for (int32 Index = bDoubleQuoted ? 1 : 0; Index < RawValue.Len(); ++Index)
	{
		TCHAR Char = RawValue[Index];
		bool bEscaped = false;
		if (Char == TEXT('\\'))
		{
			if (Index + 1 == RawValue.Len())
			{
				return NullOpt;
			}
			const TCHAR Next = RawValue[Index + 1];
			bEscaped = !bDoubleQuoted
				|| Next == TEXT('"') || Next == TEXT('\\') || Next == TEXT('$') || Next == TEXT('`');
			if (bEscaped)
			{
				Char = Next;
				++Index;
			}
		}
		else if (Char == TEXT('"'))
		{
			if (!bDoubleQuoted || !IsEndOfValue(RawValue.RightChop(Index + 1)))
			{
				return NullOpt;
			}
			return Value;
		}
		else if (Char == TEXT('\'') && !bDoubleQuoted)
		{
			return NullOpt;
		}
		else if (Char == TEXT('#') && !bDoubleQuoted && Value.Len() > TrimmedLen)
		{
			// A # after unescaped whitespace starts a comment.
			break;
		}
		Value.AppendChar(Char);
		if (bEscaped || !FChar::IsWhitespace(Char))
		{
			TrimmedLen = Value.Len();
		}
	}

	// A double-quoted value that gets here never found its closing quote.
	if (bDoubleQuoted)
	{
		return NullOpt;
	}
	Value.LeftInline(TrimmedLen, EAllowShrinking::No);
	return Value;
}

TMap<FString, FString> ParseOsReleaseLines(TConstArrayView<FString> Lines)
{
	TMap<FString, FString> Contents;
	for (const FString& Line : Lines)
	{
		// Trailing whitespace is left for DecodeOsReleaseValue, since it can be escaped.
		const FStringView CleanLine = FStringView(Line).TrimStart();
		int32 EqualsIndex = INDEX_NONE;
		if (CleanLine.StartsWith(TEXT('#')) || !CleanLine.FindChar(TEXT('='), EqualsIndex))
		{
			continue;
		}

		const FStringView Key = CleanLine.Left(EqualsIndex).TrimEnd();
		if (Key.IsEmpty())
		{
			continue;
		}

		if (TOptional<FString> Value = DecodeOsReleaseValue(CleanLine.RightChop(EqualsIndex + 1)))
		{
			Contents.Add(FString(Key), MoveTemp(*Value));
		}
	}
	return Contents;
}

} // namespace UE::Core::Private
