// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "VerseVM/JIT/VVMJITConfig.h"

#if WITH_VERSE_VM_JIT

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "HAL/PlatformAtomics.h"
#include "HAL/PlatformMemory.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Templates/AlignmentTemplates.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "VerseVM/VVMLog.h"
#include <bit>
#include <limits>
#include <type_traits>

#endif // WITH_VERSE_VM_JIT
