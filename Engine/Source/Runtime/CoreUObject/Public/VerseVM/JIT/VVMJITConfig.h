// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"
#include "Misc/Build.h"

#ifndef WITH_VERSE_VM_JIT
#define WITH_VERSE_VM_JIT (WITH_VERSE_VM && WITH_SERVER_CODE && (PLATFORM_WINDOWS || PLATFORM_LINUX) && (PLATFORM_CPU_X86_FAMILY || PLATFORM_CPU_ARM_FAMILY))
#endif

#define WITH_VERSE_VM_JIT_DISASSEMBLER (WITH_VERSE_VM_JIT && !UE_BUILD_SHIPPING)
