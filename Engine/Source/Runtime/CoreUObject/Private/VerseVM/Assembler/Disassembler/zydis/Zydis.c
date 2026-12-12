// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2025 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * Compiles the amalgamated Zydis sources into the module. This is a C translation unit, so the
 * gate is spelled with the compiler-provided architecture macros and the UBT global definitions
 * rather than with VVMJITConfig.h. It must stay in sync with WITH_VERSE_VM_JIT_DISASSEMBLER.
 */

#if (defined(WITH_VERSE_VM_JIT) ? WITH_VERSE_VM_JIT : (defined(WITH_VERSE_VM) && WITH_VERSE_VM && defined(WITH_SERVER_CODE) && WITH_SERVER_CODE && (defined(_WIN64) || defined(__linux__)))) && (!defined(UE_BUILD_SHIPPING) || !UE_BUILD_SHIPPING) && (defined(__x86_64__) || defined(_M_X64))

#include "Zydis.h"

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244) /* conversion, possible loss of data */
#pragma warning(disable : 4267) /* conversion from 'size_t' */
#pragma warning(disable : 4456) /* declaration hides previous local */
#pragma warning(disable : 4457) /* declaration hides function parameter */
#pragma warning(disable : 4701) /* potentially uninitialized local variable */
#pragma warning(disable : 4703) /* potentially uninitialized local pointer variable */
#pragma warning(disable : 4706) /* assignment within conditional expression */
#pragma warning(disable : 4100) /* unreferenced formal parameter */
#pragma warning(disable : 4189) /* local variable initialized but not referenced */
#pragma warning(disable : 4245) /* signed/unsigned mismatch */
#pragma warning(disable : 4389) /* signed/unsigned mismatch */
#pragma warning(disable : 4505) /* unreferenced function removed */
#pragma warning(disable : 4310) /* cast truncates constant value */
#pragma warning(disable : 4127) /* conditional expression is constant */
#pragma warning(disable : 4152) /* nonstandard extension, function/data pointer conversion */
#pragma warning(disable : 4204) /* nonstandard extension, non-constant aggregate initializer */
#pragma warning(disable : 4090) /* 'function': different 'const' qualifiers */
#pragma warning(disable : 4334) /* result of 32-bit shift implicitly converted to 64 bits */
#endif

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wundef"
#pragma clang diagnostic ignored "-Wmissing-prototypes"
#pragma clang diagnostic ignored "-Wcast-qual"
#pragma clang diagnostic ignored "-Wcast-align"
#pragma clang diagnostic ignored "-Wdocumentation"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
#pragma clang diagnostic ignored "-Wimplicit-fallthrough"
#pragma clang diagnostic ignored "-Wunused-local-typedef"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wshadow"
#pragma clang diagnostic ignored "-Wimplicit-int-conversion"
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wunused-variable"
#endif

#include "Zydis.c.inc"

#ifdef __clang__
#pragma clang diagnostic pop
#endif

#ifdef _MSC_VER
#pragma warning(pop)
#endif

#else

/* Keep the translation unit non-empty when the disassembler is compiled out. */
typedef int VerseZydisDisabled;

#endif
