// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2008-2023 Apple Inc. All rights reserved.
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

#pragma once

#include "VerseVM/Assembler/JITCommon.h"

#if WITH_VERSE_VM_JIT

namespace Verse
{

constexpr size_t RegisterSizeInBytes()
{
	return 8;
}

constexpr uint32 StackAlignmentBytes()
{
	return 16;
}

#if PLATFORM_CPU_X86_FAMILY

// Host CPU feature bits queried through cpuid once, on first use.
struct FX86CPUFeatures
{
	static bool SupportsSSE3() { return Get().bSSE3; }
	static bool SupportsSupplementalSSE3() { return Get().bSupplementalSSE3; }
	static bool SupportsSSE4_1() { return Get().bSSE4_1; }
	static bool SupportsSSE4_2() { return Get().bSSE4_2; }
	static bool SupportsPOPCNT() { return Get().bPOPCNT; }
	static bool SupportsAVX() { return Get().bAVX; }
	static bool SupportsAVX2() { return Get().bAVX2; }
	static bool SupportsBMI1() { return Get().bBMI1; }
	static bool SupportsLZCNT() { return Get().bLZCNT; }

private:
	static const FX86CPUFeatures& Get();

	FX86CPUFeatures();

	bool bSSE3 = false;
	bool bSupplementalSSE3 = false;
	bool bSSE4_1 = false;
	bool bSSE4_2 = false;
	bool bPOPCNT = false;
	bool bAVX = false;
	bool bAVX2 = false;
	bool bBMI1 = false;
	bool bLZCNT = false;
};

#endif // PLATFORM_CPU_X86_FAMILY

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
