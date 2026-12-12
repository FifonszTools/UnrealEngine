// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2013-2023 Apple Inc. All rights reserved.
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

#include "VerseVM/Assembler/CPU.h"

#if WITH_VERSE_VM_JIT && PLATFORM_CPU_X86_FAMILY

#if PLATFORM_WINDOWS
#include <intrin.h>
#else
#include <cpuid.h>
#endif

namespace Verse
{

namespace
{
struct FCPUIDResult
{
	uint32 EAX = 0;
	uint32 EBX = 0;
	uint32 ECX = 0;
	uint32 EDX = 0;
};

FCPUIDResult GetCPUID(uint32 Leaf, uint32 SubLeaf = 0)
{
	FCPUIDResult Result;
#if PLATFORM_WINDOWS
	int Info[4] = {0, 0, 0, 0};
	__cpuidex(Info, static_cast<int>(Leaf), static_cast<int>(SubLeaf));
	Result.EAX = static_cast<uint32>(Info[0]);
	Result.EBX = static_cast<uint32>(Info[1]);
	Result.ECX = static_cast<uint32>(Info[2]);
	Result.EDX = static_cast<uint32>(Info[3]);
#else
	__get_cpuid_count(Leaf, SubLeaf, &Result.EAX, &Result.EBX, &Result.ECX, &Result.EDX);
#endif
	return Result;
}
} // namespace

FX86CPUFeatures::FX86CPUFeatures()
{
	const FCPUIDResult Leaf1 = GetCPUID(0x1);
	bSSE3 = (Leaf1.ECX & (1u << 0)) != 0;
	bSupplementalSSE3 = (Leaf1.ECX & (1u << 9)) != 0;
	bSSE4_1 = (Leaf1.ECX & (1u << 19)) != 0;
	bSSE4_2 = (Leaf1.ECX & (1u << 20)) != 0;
	bPOPCNT = (Leaf1.ECX & (1u << 23)) != 0;
	bAVX = (Leaf1.ECX & (1u << 28)) != 0;

	if (GetCPUID(0x0).EAX >= 0x7)
	{
		const FCPUIDResult Leaf7 = GetCPUID(0x7);
		bBMI1 = (Leaf7.EBX & (1u << 3)) != 0;
		bAVX2 = bAVX && ((Leaf7.EBX & (1u << 5)) != 0);
	}

	const FCPUIDResult ExtendedLeaf1 = GetCPUID(0x80000001);
	bLZCNT = (ExtendedLeaf1.ECX & (1u << 5)) != 0;
}

const FX86CPUFeatures& FX86CPUFeatures::Get()
{
	static const FX86CPUFeatures Features;
	return Features;
}

} // namespace Verse

#endif // WITH_VERSE_VM_JIT && PLATFORM_CPU_X86_FAMILY
