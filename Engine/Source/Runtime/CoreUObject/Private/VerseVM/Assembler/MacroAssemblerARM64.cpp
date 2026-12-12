// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2013-2024 Apple Inc. All rights reserved.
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

#include "VerseVM/Assembler/MacroAssemblerARM64.h"

#if WITH_VERSE_VM_JIT && PLATFORM_CPU_ARM_FAMILY

#include <mutex>

#if PLATFORM_APPLE
#include <sys/sysctl.h>
#elif PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#elif PLATFORM_LINUX || PLATFORM_ANDROID
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

namespace Verse
{

void FMacroAssemblerARM64::collectCPUFeatures()
{
	static std::once_flag OnceKey;
	std::call_once(OnceKey, []() {
#if PLATFORM_LINUX || PLATFORM_ANDROID
		const uint64 HwCaps = getauxval(AT_HWCAP);
		const uint64 HwCaps2 = getauxval(AT_HWCAP2);

#if !defined(HWCAP_ATOMICS)
#define HWCAP_ATOMICS (1 << 8)
#endif
#if !defined(HWCAP_FPHP)
#define HWCAP_FPHP (1 << 9)
#endif
#if !defined(HWCAP_ASIMDHP)
#define HWCAP_ASIMDHP (1 << 10)
#endif
#if !defined(HWCAP_JSCVT)
#define HWCAP_JSCVT (1 << 13)
#endif
#if !defined(HWCAP_SHA3)
#define HWCAP_SHA3 (1 << 17)
#endif
#if !defined(HWCAP_ASIMDDP)
#define HWCAP_ASIMDDP (1 << 20)
#endif
#if !defined(HWCAP2_FRINT)
#define HWCAP2_FRINT (1 << 8)
#endif

		s_lseCheckState = (HwCaps & HWCAP_ATOMICS) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
		s_jscvtCheckState = (HwCaps & HWCAP_JSCVT) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
		s_float16CheckState = ((HwCaps & HWCAP_FPHP) && (HwCaps & HWCAP_ASIMDHP)) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
		s_frintCheckState = (HwCaps2 & HWCAP2_FRINT) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
		s_sha3CheckState = (HwCaps & HWCAP_SHA3) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
		s_dotProdCheckState = (HwCaps & HWCAP_ASIMDDP) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
#elif PLATFORM_APPLE
		auto CheckCPU = [](const char* Name) {
			uint32 Val = 0;
			size_t ValSize = sizeof(Val);
			int Rc = sysctlbyname(Name, &Val, &ValSize, nullptr, 0);
			return (Rc >= 0 && Val) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
		};

		s_lseCheckState = CheckCPU("hw.optional.arm.FEAT_LSE");
		s_jscvtCheckState = CheckCPU("hw.optional.arm.FEAT_JSCVT");
		s_float16CheckState = CheckCPU("hw.optional.arm.FEAT_FP16");
		s_frintCheckState = CheckCPU("hw.optional.arm.FEAT_FRINTTS");
		s_sha3CheckState = CheckCPU("hw.optional.arm.FEAT_SHA3");
		s_dotProdCheckState = CheckCPU("hw.optional.arm.FEAT_DotProd");
#elif PLATFORM_WINDOWS
#if !defined(PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE)
#define PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE 34
#endif
#if !defined(PF_ARM_V82_DP_INSTRUCTIONS_AVAILABLE)
#define PF_ARM_V82_DP_INSTRUCTIONS_AVAILABLE 43
#endif
#if !defined(PF_ARM_V83_JSCVT_INSTRUCTIONS_AVAILABLE)
#define PF_ARM_V83_JSCVT_INSTRUCTIONS_AVAILABLE 44
#endif
#if !defined(PF_ARM_SHA3_INSTRUCTIONS_AVAILABLE)
#define PF_ARM_SHA3_INSTRUCTIONS_AVAILABLE 64
#endif
#if !defined(PF_ARM_V82_FP16_INSTRUCTIONS_AVAILABLE)
#define PF_ARM_V82_FP16_INSTRUCTIONS_AVAILABLE 67
#endif
		s_lseCheckState = IsProcessorFeaturePresent(PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
		s_jscvtCheckState = IsProcessorFeaturePresent(PF_ARM_V83_JSCVT_INSTRUCTIONS_AVAILABLE) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
		s_float16CheckState = IsProcessorFeaturePresent(PF_ARM_V82_FP16_INSTRUCTIONS_AVAILABLE) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
		s_frintCheckState = ECPUIDCheckState::Clear;
		s_sha3CheckState = IsProcessorFeaturePresent(PF_ARM_SHA3_INSTRUCTIONS_AVAILABLE) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
		s_dotProdCheckState = IsProcessorFeaturePresent(PF_ARM_V82_DP_INSTRUCTIONS_AVAILABLE) ? ECPUIDCheckState::Set : ECPUIDCheckState::Clear;
#endif

		if (s_lseCheckState == ECPUIDCheckState::NotChecked)
		{
			s_lseCheckState = ECPUIDCheckState::Clear;
		}
		if (s_jscvtCheckState == ECPUIDCheckState::NotChecked)
		{
			s_jscvtCheckState = ECPUIDCheckState::Clear;
		}
		if (s_float16CheckState == ECPUIDCheckState::NotChecked)
		{
			s_float16CheckState = ECPUIDCheckState::Clear;
		}
		if (s_frintCheckState == ECPUIDCheckState::NotChecked)
		{
			s_frintCheckState = ECPUIDCheckState::Clear;
		}
		if (s_sha3CheckState == ECPUIDCheckState::NotChecked)
		{
			s_sha3CheckState = ECPUIDCheckState::Clear;
		}
		if (s_dotProdCheckState == ECPUIDCheckState::NotChecked)
		{
			s_dotProdCheckState = ECPUIDCheckState::Clear;
		}
	});
}

FMacroAssemblerARM64::ECPUIDCheckState FMacroAssemblerARM64::s_lseCheckState = FMacroAssemblerARM64::ECPUIDCheckState::NotChecked;
FMacroAssemblerARM64::ECPUIDCheckState FMacroAssemblerARM64::s_jscvtCheckState = FMacroAssemblerARM64::ECPUIDCheckState::NotChecked;
FMacroAssemblerARM64::ECPUIDCheckState FMacroAssemblerARM64::s_float16CheckState = FMacroAssemblerARM64::ECPUIDCheckState::NotChecked;
FMacroAssemblerARM64::ECPUIDCheckState FMacroAssemblerARM64::s_frintCheckState = FMacroAssemblerARM64::ECPUIDCheckState::NotChecked;
FMacroAssemblerARM64::ECPUIDCheckState FMacroAssemblerARM64::s_sha3CheckState = FMacroAssemblerARM64::ECPUIDCheckState::NotChecked;
FMacroAssemblerARM64::ECPUIDCheckState FMacroAssemblerARM64::s_dotProdCheckState = FMacroAssemblerARM64::ECPUIDCheckState::NotChecked;

} // namespace Verse

#endif // WITH_VERSE_VM_JIT && PLATFORM_CPU_ARM_FAMILY
