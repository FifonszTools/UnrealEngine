// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseVM/VVMFloatPrinting.h"
#include "Containers/StringFwd.h"
#include "Containers/StringView.h"
#include "Misc/AssertionMacros.h"
#include "Misc/StringBuilder.h"
#include "VerseVM/VVMFloat.h"
#include "VerseVM/VVMNativeString.h"
#include "VerseVM/VVMUnreachable.h"

#ifndef PLATFORM_COMPILER_IWYU
#define PLATFORM_COMPILER_IWYU 0
#endif

// PS4's standard library predates <version>; it has no floating-point to_chars either.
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
#endif

namespace Verse
{
void AppendDecimalToString(FUtf8StringBuilderBase& Builder, VFloat Float, EFloatStringFormat Format)
{
#if !HAS_FP_CHARCONV
	Format = EFloatStringFormat::Legacy;
#endif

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
	else if (Format == EFloatStringFormat::Legacy)
	{
		// This reproduces the original behavior of Verse's ToString(:float) function, but isn't ideal:
		// - It prints no more than 6 digits after the decimal point, while 64-bit floats may require hundreds of digits after the decimal point for exact reproduction.
		// - It prints 6 digits regardless of whether they are needed.
		// - It doesn't always print a decimal point, which might be desirable to ensure the output is syntactically distinct from integers.
#if HAS_FP_CHARCONV
		// Same output as %f, but exact on every platform: some C libraries' %f drop digits past ~20 significant figures.
		// 309 integer digits for the largest double, plus sign, point, 6 decimals.
		constexpr size_t NumBufferChars = 320;
		char Buffer[NumBufferChars];
		std::to_chars_result Result = std::to_chars(Buffer, Buffer + NumBufferChars, Float.AsDouble(), std::chars_format::fixed, 6);
		if (!ensure(Result.ec == std::errc{}))
		{
			Builder.Append(UTF8TEXT("<std::to_chars error>"));
			return;
		}
		Builder.Append(FUtf8StringView(Buffer, IntCastChecked<int32>(Result.ptr - Buffer)));
#else
		Builder.Appendf(UTF8TEXT("%f"), Float.AsDouble());
#endif
	}
	else
	{
		check(Format == EFloatStringFormat::ShortestOfFixedOrScientific);

#if HAS_FP_CHARCONV
		// Use std::to_chars to convert the VFloat to a decimal string.
		// 32 characters is enough to losslessly represent any VFloat with the default "general" format that allows scientific notation.
		constexpr size_t NumBufferChars = 32;
		char Buffer[NumBufferChars];
		char* const BufferEnd = Buffer + NumBufferChars;
		std::to_chars_result Result = std::to_chars(Buffer, BufferEnd, Float.AsDouble());
		if (!ensure(Result.ec == std::errc{}))
		{
			Builder.Append(UTF8TEXT("<std::to_chars error>"));
			return;
		}

		// Check whether the resulting string has a decimal point or exponent.
		bool bHasDecimalPointOrExponent = false;
		for (char* Ptr = Buffer; Ptr != Result.ptr; ++Ptr)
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
			check(Result.ptr + 2 < BufferEnd);
			*Result.ptr++ = '.';
			*Result.ptr++ = '0';
		}

		*Result.ptr = 0;
		Builder.Append(FUtf8StringView(Buffer, IntCastChecked<int32>(Result.ptr - Buffer)));
#else
		VERSE_UNREACHABLE();
#endif
	}
}
} // namespace Verse

#undef HAS_FP_CHARCONV