// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/Legacy/Semantics/IntegerLiteralParser.h"
#include "Compiler/Legacy/VerseLegacyPrelude.h"

#include <cstdint>

namespace VerseLegacy
{

namespace
{

struct SParsedUnsigned64
{
	uint64_t Value = 0;
	bool bOverflowed = false;
};

constexpr bool IsAsciiSpace(UTF8Char C)
{
	return C == ' ' || (C >= '\t' && C <= '\r');
}

constexpr int32_t CharToDigit(UTF8Char C)
{
	if (C >= '0' && C <= '9')
	{
		return static_cast<int32_t>(C - '0');
	}
	if (C >= 'a' && C <= 'z')
	{
		return static_cast<int32_t>(C - 'a') + 10;
	}
	if (C >= 'A' && C <= 'Z')
	{
		return static_cast<int32_t>(C - 'A') + 10;
	}
	return -1;
}

/**
 * Bounded unsigned 64-bit integer parser matching C's strtoull semantics without requiring
 * NUL termination or mutating errno.
 *
 * Adapted from LLVM's llvm-libc strtointeger implementation
 * (llvm-project/libc/src/__support/str_to_integer.h, Apache-2.0 WITH LLVM-exception),
 * modified to operate on an explicit [Begin, End) byte range and return overflow status
 * directly instead of setting errno.
 */
SParsedUnsigned64 ParseUnsigned64(const CUTF8StringView& Text, int32_t Base)
{
	const UTF8Char* Cur = Text._Begin;
	const UTF8Char* const End = Text._End;

	while (Cur < End && IsAsciiSpace(*Cur))
	{
		++Cur;
	}

	bool bIsNegative = false;
	if (Cur < End)
	{
		if (*Cur == '-')
		{
			bIsNegative = true;
			++Cur;
		}
		else if (*Cur == '+')
		{
			++Cur;
		}
	}

	if (Base == 0)
	{
		if (Cur < End && *Cur == '0')
		{
			if ((Cur + 2) < End && (Cur[1] == 'x' || Cur[1] == 'X') && CharToDigit(Cur[2]) >= 0 && CharToDigit(Cur[2]) < 16)
			{
				Base = 16;
				Cur += 2;
			}
			else
			{
				Base = 8;
			}
		}
		else
		{
			Base = 10;
		}
	}
	else if (Base == 16)
	{
		if ((Cur + 2) < End && Cur[0] == '0' && (Cur[1] == 'x' || Cur[1] == 'X') && CharToDigit(Cur[2]) >= 0 && CharToDigit(Cur[2]) < 16)
		{
			Cur += 2;
		}
	}

	const uint64_t UnsignedBase = static_cast<uint64_t>(Base);
	const uint64_t Cutoff = UINT64_MAX / UnsignedBase;
	const uint64_t Cutlim = UINT64_MAX % UnsignedBase;

	uint64_t Result = 0;
	bool bOverflowed = false;

	while (Cur < End)
	{
		const int32_t Digit = CharToDigit(*Cur);
		if (Digit < 0 || Digit >= Base)
		{
			break;
		}
		++Cur;

		const uint64_t UnsignedDigit = static_cast<uint64_t>(Digit);
		if (bOverflowed || Result > Cutoff || (Result == Cutoff && UnsignedDigit > Cutlim))
		{
			bOverflowed = true;
			Result = UINT64_MAX;
		}
		else
		{
			Result = Result * UnsignedBase + UnsignedDigit;
		}
	}

	if (bOverflowed)
	{
		return { UINT64_MAX, true };
	}

	if (bIsNegative)
	{
		Result = 0u - Result;
	}

	return { Result, false };
}

} // namespace

SParsedIntegerLiteral ParseIntegerLiteralSourceText(const CUTF8StringView& SourceTextView, bool bUseLegacyOctal)
{
	SParsedIntegerLiteral Result;

	// Determine base explicitly. Parsing with base=0 would auto-detect a leading '0' as
	// octal - which is exactly the legacy behavior we either want to opt in to or warn
	// about, depending on bUseLegacyOctal.
	int32_t Base = 10;
	if (SourceTextView.ByteLen() >= 2 && SourceTextView[0] == '0' && (SourceTextView[1] == 'x' || SourceTextView[1] == 'X'))
	{
		Base = 16;
	}

	const SParsedUnsigned64 Correct = ParseUnsigned64(SourceTextView, Base);

	if (!bUseLegacyOctal)
	{
		Result.Magnitude = Correct.Value;
		Result.bOverflowed = Correct.bOverflowed;
		return Result;
	}

	// Legacy: reparse with base=0 so leading '0' means octal. If the legacy interpretation
	// differs from the version-correct one, set the flag - the analyzer turns this into the
	// deprecated-octal-literal warning at the use site.
	const SParsedUnsigned64 Legacy = ParseUnsigned64(SourceTextView, 0);

	Result.Magnitude = Legacy.Value;
	Result.bOverflowed = Legacy.bOverflowed;
	Result.bLegacyOctalUsed = (Legacy.Value != Correct.Value);
	return Result;
}

} // namespace uLang
