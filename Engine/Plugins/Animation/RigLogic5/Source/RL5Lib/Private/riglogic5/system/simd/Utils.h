// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/utils/Macros.h"

#ifdef _MSC_VER
    #pragma warning(push)
    #pragma warning(disable : 4365 4987)
#endif
#include <cstdint>
#ifdef _MSC_VER
    #pragma warning(pop)
#endif

namespace rl5 {

// The model a Default request selects where the regions are on.
constexpr FloatingPointModel kDefaultFloatingPointModel = FloatingPointModel::Precise;

// The arm of a family `features` runs: `fast` under a request resolved to Fast, `precise` under every other.
template<typename TArm>
const TArm& armOf(const ActiveFeatures& features, const TArm& precise, const TArm& fast) {
    return (features.floatingPointModel == FloatingPointModel::Fast) ? fast : precise;
}

static_assert((InstructionSet::SSE < InstructionSet::AVX) && (InstructionSet::AVX < InstructionSet::AVX512),
              "the x86 InstructionSet values must order by width");

// Whether the configured set `requested` may be served by the built set `instructionSet`: Any by every set, Scalar by
// none of the vector sets, an x86 or NEON set by one of its own family no wider than itself or by any of the other.
inline bool accepts(InstructionSet requested, InstructionSet instructionSet) {
    if (requested == InstructionSet::Any) {
        return true;
    }
    if (requested == InstructionSet::Scalar) {
        return false;
    }
    const bool sameFamily = ((requested == InstructionSet::NEON) == (instructionSet == InstructionSet::NEON));
    return !sameFamily || (instructionSet <= requested);
}

// Whether `features` reports what a set's kernels for a requested storage run on: the set and every feature its kernel
// TUs declare (Macros.h), each on its own, since a kernel elevated past the binary's baseline runs nowhere else, except
// F16C, which an x86 set asks only where `storage` is HalfFloat: the half kernels alone issue the F16C loads (the AVX and
// AVX512 regions declare it for the half kernels they hold beside the float ones), and a HalfFloat request on a machine
// without F16C resolves to the scalar set. Without runtime detection every set and feature is taken as present.
inline bool supports(const trimd::CPUFeatures& features, InstructionSet instructionSet, FloatingPointType storage) {
#ifdef RL5_DISABLE_RUNTIME_FEATURE_DETECTION
    RL5_UNUSED(features);
    RL5_UNUSED(storage);
    return instructionSet != InstructionSet::Any;
#else
    const bool halfLoads = (storage != FloatingPointType::HalfFloat) || features.F16C;
    #ifdef RL5_BUILD_WITH_AVX2
    const bool avx2 = features.AVX2;
    #else
    const bool avx2 = true;
    #endif  // RL5_BUILD_WITH_AVX2
    #ifdef RL5_BUILD_WITH_FMA
    const bool fma = features.FMA3;
    #else
    const bool fma = true;
    #endif  // RL5_BUILD_WITH_FMA
    switch (instructionSet) {
    case InstructionSet::SSE:
        return features.SSE2 && features.SSE3 && features.SSSE3 && features.SSE41 && features.SSE42 && halfLoads;
    case InstructionSet::AVX:
        return features.AVX && avx2 && fma && halfLoads;
    case InstructionSet::AVX512:
        return features.AVX512 && features.FMA3 && halfLoads;
    case InstructionSet::NEON:
        return features.NEON;
    case InstructionSet::Scalar:
        return true;
    case InstructionSet::Any:
    default:
        return false;
    }
#endif      // RL5_DISABLE_RUNTIME_FEATURE_DETECTION
}

// The request resolved against `features`, this machine's by default: the widest set the build has, `features`
// reports and `cpu` accepts, and half storage where the build has it, `cpu` asks for it and `features` has the
// half <-> float conversion (HF2F: the kernels load halves into float vectors and compute in float, so half
// arithmetic is never required). Without runtime detection the conversion is taken as present, so the build's
// widest set answers.
inline ActiveFeatures getActiveFeatures(const CPUOptions& cpu, trimd::CPUFeatures features = trimd::getCPUFeatures()) {
#ifdef RL5_DISABLE_RUNTIME_FEATURE_DETECTION
    features.HF2F = true;
#endif  // RL5_DISABLE_RUNTIME_FEATURE_DETECTION
    ActiveFeatures result = {};
#if defined(TRIMD_FP_REGIONS_AVAILABLE)
    result.floatingPointModel =
        (cpu.floatingPointModel == FloatingPointModel::Default) ? kDefaultFloatingPointModel : cpu.floatingPointModel;
#else
    result.floatingPointModel = FloatingPointModel::Default;
#endif  // defined(TRIMD_FP_REGIONS_AVAILABLE)
    RL5_UNUSED(cpu);
    RL5_UNUSED(features);

    // The storage the request names where the build has half floats, which a set's support is asked under; the
    // storage resolved needs the conversion besides.
    FloatingPointType requested = FloatingPointType::Float;
#ifdef RL5_BUILD_WITH_HALF_FLOATS
    if (cpu.floatingPointType == FloatingPointType::HalfFloat) {
        requested = FloatingPointType::HalfFloat;
    }
#endif  // RL5_BUILD_WITH_HALF_FLOATS
    const FloatingPointType storage = (features.HF2F ? requested : FloatingPointType::Float);
    RL5_UNUSED(requested);
    RL5_UNUSED(storage);

#ifdef RL5_BUILD_WITH_AVX512
    if (supports(features, InstructionSet::AVX512, requested) && accepts(cpu.instructionSet, InstructionSet::AVX512)) {
        result.instructionSet = InstructionSet::AVX512;
        result.floatingPointType = storage;
        return result;
    }
#endif  // RL5_BUILD_WITH_AVX512

#ifdef RL5_BUILD_WITH_AVX
    if (supports(features, InstructionSet::AVX, requested) && accepts(cpu.instructionSet, InstructionSet::AVX)) {
        result.instructionSet = InstructionSet::AVX;
        result.floatingPointType = storage;
        return result;
    }
#endif  // RL5_BUILD_WITH_AVX

#ifdef RL5_BUILD_WITH_SSE
    if (supports(features, InstructionSet::SSE, requested) && accepts(cpu.instructionSet, InstructionSet::SSE)) {
        result.instructionSet = InstructionSet::SSE;
        result.floatingPointType = storage;
        return result;
    }
#endif  // RL5_BUILD_WITH_SSE

#ifdef RL5_BUILD_WITH_NEON
    if (supports(features, InstructionSet::NEON, requested) && accepts(cpu.instructionSet, InstructionSet::NEON)) {
        result.instructionSet = InstructionSet::NEON;
        result.floatingPointType = storage;
        return result;
    }
#endif  // RL5_BUILD_WITH_NEON

    result.instructionSet = InstructionSet::Scalar;
    result.floatingPointType = FloatingPointType::Float;
    return result;
}

// The set, storage type and model `cpu` states, read as stated: of a resolved Configuration's, what its modules run.
inline ActiveFeatures featuresOf(const CPUOptions& cpu) {
    return ActiveFeatures{cpu.instructionSet, cpu.floatingPointType, cpu.floatingPointModel};
}

// `config` with its CPU part what `active()` answers: the one resolve, made by the entries (`RigLogic::create` and
// `validate`, `CompiledUnits::validate`, `RigUnitsFilter`, and the static `RigLogic::dump` for the set its cook runs),
// which hand the result to every module, check and writer below them, each reading it as handed (the Restore check reads
// the storage type and the set as stated). Resolving the result again answers it unchanged.
inline Configuration resolved(const Configuration& config) {
    const ActiveFeatures active = config.active();
    Configuration result = config;
    result.cpu.instructionSet = active.instructionSet;
    result.cpu.floatingPointType = active.floatingPointType;
    result.cpu.floatingPointModel = active.floatingPointModel;
    return result;
}

}  // namespace rl5
