// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseVM/VVMFloatPrinting.h"
#include "Containers/StringFwd.h"
#include "Containers/StringView.h"
#include "Misc/AssertionMacros.h"
#include "Misc/StringBuilder.h"
#include "VerseVM/VVMFloat.h"
#include "VerseVM/VVMNativeString.h"

#ifndef PLATFORM_COMPILER_IWYU
#define PLATFORM_COMPILER_IWYU 0
#endif

// Some standard libraries predate <version> and lack floating-point std::to_chars.
#if __has_include(<version>)
#include <version>
#endif

// Use floating-point std::to_chars wherever the standard library provides it. libc++ declares it where its runtime
// has it, but doesn't define __cpp_lib_to_chars yet, so ask its availability macro instead.
#if PLATFORM_WINDOWS || PLATFORM_LINUX || PLATFORM_COMPILER_IWYU || defined(__cpp_lib_to_chars)
#define HAS_FP_CHARCONV 1
#elif defined(_LIBCPP_VERSION) && defined(_LIBCPP_AVAILABILITY_HAS_TO_CHARS_FLOATING_POINT)
#define HAS_FP_CHARCONV _LIBCPP_AVAILABILITY_HAS_TO_CHARS_FLOATING_POINT
#else
#define HAS_FP_CHARCONV 0
#endif

#if HAS_FP_CHARCONV
#include <charconv>
#elif defined(UE_USE_FMT_FOR_FLOAT_PRINTING) && UE_USE_FMT_FOR_FLOAT_PRINTING
// Use the bundled header-only formatter where the standard library lacks floating-point to_chars.
THIRD_PARTY_INCLUDES_START
#pragma push_macro("FMT_HEADER_ONLY")
#define FMT_HEADER_ONLY 1
// On some consoles, fmt 8.1.1 enables consteval even though its string view constructor isn't constexpr.
#pragma push_macro("FMT_CONSTEVAL")
#define FMT_CONSTEVAL
#include <fmt/format.h>
#pragma pop_macro("FMT_CONSTEVAL")
#pragma pop_macro("FMT_HEADER_ONLY")
THIRD_PARTY_INCLUDES_END
#else
#define UE_VERSE_LEGACY_FLOAT_PRINTING_ONLY 1
#endif

namespace Verse
{
void AppendDecimalToString(FUtf8StringBuilderBase& Builder, VFloat Float, EFloatStringFormat Format)
{
	if (Float.IsNaN())
	{
		Builder.Append(UTF8TEXT("NaN"));
	}
	else if (Float == VFloat::Infinity())
	{
		Builder.Append(UTF8TEXT("Inf"));
	}
	else if (Float == -VFloat::Infinity())
	{
		Builder.Append(UTF8TEXT("-Inf"));
	}
#ifdef UE_VERSE_LEGACY_FLOAT_PRINTING_ONLY
	else
	{
		Builder.Appendf(UTF8TEXT("%f"), Float.AsDouble());
	}
#else
	else if (Format == EFloatStringFormat::Legacy)
	{
		// This reproduces the original behavior of Verse's ToString(:float) function, but isn't ideal:
		// - It prints no more than 6 digits after the decimal point, while 64-bit floats may require hundreds of digits after the decimal point for exact reproduction.
		// - It prints 6 digits regardless of whether they are needed.
		// - It doesn't always print a decimal point, which might be desirable to ensure the output is syntactically distinct from integers.
		// 309 integer digits for the largest double, plus sign, point, 6 decimals.
		constexpr size_t NumBufferChars = 320;
		char Buffer[NumBufferChars];
#if HAS_FP_CHARCONV
		std::to_chars_result Result = std::to_chars(Buffer, Buffer + NumBufferChars, Float.AsDouble(), std::chars_format::fixed, 6);
		if (!ensure(Result.ec == std::errc{}))
		{
			Builder.Append(UTF8TEXT("<std::to_chars error>"));
			return;
		}
		Builder.Append(FUtf8StringView(Buffer, IntCastChecked<int32>(Result.ptr - Buffer)));
#else
		// Some C libraries lose significant digits on large values with %f.
		const auto Result = fmt::format_to_n(Buffer, NumBufferChars, "{:.6f}", Float.AsDouble());
		if (!ensure(Result.size <= NumBufferChars))
		{
			Builder.Append(UTF8TEXT("<fmt error>"));
			return;
		}
		Builder.Append(FUtf8StringView(Buffer, IntCastChecked<int32>(Result.size)));
#endif
	}
	else
	{
		check(Format == EFloatStringFormat::ShortestOfFixedOrScientific);

		// 32 characters is enough to losslessly represent any VFloat in general format plus optional ".0".
		constexpr size_t NumBufferChars = 32;
		char Buffer[NumBufferChars];
		char* const BufferEnd = Buffer + NumBufferChars;
#if HAS_FP_CHARCONV
		std::to_chars_result Result = std::to_chars(Buffer, BufferEnd, Float.AsDouble());
		if (!ensure(Result.ec == std::errc{}))
		{
			Builder.Append(UTF8TEXT("<std::to_chars error>"));
			return;
		}
		char* ResultEnd = Result.ptr;
#else
		const auto Result = fmt::format_to_n(Buffer, NumBufferChars, "{}", Float.AsDouble());
		if (!ensure(Result.size + 2 < NumBufferChars))
		{
			Builder.Append(UTF8TEXT("<fmt error>"));
			return;
		}
		char* ResultEnd = Result.out;
#endif

		// Check whether the resulting string has a decimal point or exponent.
		bool bHasDecimalPointOrExponent = false;
		for (char* Ptr = Buffer; Ptr != ResultEnd; ++Ptr)
		{
			if (*Ptr == '.' || *Ptr == 'e')
			{
				bHasDecimalPointOrExponent = true;
				break;
			}
		}

		// If not, append a ".0" to ensure the resulting string is syntactically distinct from an integer.
		if (!bHasDecimalPointOrExponent)
		{
			check(ResultEnd + 2 < BufferEnd);
			*ResultEnd++ = '.';
			*ResultEnd++ = '0';
		}

		*ResultEnd = 0;
		Builder.Append(FUtf8StringView(Buffer, IntCastChecked<int32>(ResultEnd - Buffer)));
	}
#endif
}
} // namespace Verse

#undef UE_VERSE_LEGACY_FLOAT_PRINTING_ONLY
#undef HAS_FP_CHARCONV