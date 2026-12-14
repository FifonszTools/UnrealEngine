// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/system/simd/Utils.h"

#include <cstdint>
#include <type_traits>

namespace rl5 {

// The instruction set as a TRiMD Meta: every vector of ISAVectors<S, M, T> carries Meta<S, T>, so a kernel or a tdm body
// instantiated over a set's vectors by the TUs of two sets is two symbols, each compiled in its own target region,
// where one TRiMD type would be one COMDAT the linker fills with whichever set's copy it meets first. T is the storage
// of a set whose half-float kernels compile under a target of their own, SSE's (Macros.h), and Float everywhere else.
template<InstructionSet S, FloatingPointType T = FloatingPointType::Float>
struct Meta {};

// The widest of an instruction set's three vectors that is the set's own register, not a fallback composite.
template<typename TF512, typename TF256, typename TF128>
using WidestNativeVec = typename std::conditional<
    std::is_same<TF512, trimd::fallback::T512<TF256>>::value,
    typename std::conditional<std::is_same<TF256, trimd::fallback::T256<TF128>>::value, TF128, TF256>::type,
    TF512>::type;

// The vector a tail of lanes shorter than one WidestNativeVec runs as: TF256 under a native TF512, the widest native
// vector itself elsewhere, where no narrower native vector exists.
template<typename TF512, typename TF256, typename TF128>
using TailVec = typename std::conditional<std::is_same<WidestNativeVec<TF512, TF256, TF128>, TF512>::value,
                                          TF256,
                                          WidestNativeVec<TF512, TF256, TF128>>::type;

// Whether the lane kernels tile WidestNativeVec: the native 8- and 16-lane vectors and NEON's 4-lane one, under
// which the Joints step of a face rig reads 0.83-0.91 of lane by lane at 4-64 lanes and the ML step of an ML face rig
// 0.49-0.85 on the Cortex-A57 (riglogic5-fzg); SSE's 4-lane vector measured as a wash against the one-lane
// kernels (kernel-strategies-research).
// A vector type trimd synthesizes from two of the next width down, standing in for a width the set lacks.
template<typename TFVec>
struct IsSynthesizedWidth : std::false_type {};

template<typename THalfWidth>
struct IsSynthesizedWidth<trimd::fallback::T256<THalfWidth>> : std::true_type {};

template<typename THalfWidth>
struct IsSynthesizedWidth<trimd::fallback::T512<THalfWidth>> : std::true_type {};

template<typename TF512, typename TF256, typename TF128>
struct LaneKernelTiles
    : std::integral_constant<bool, (WidestNativeVec<TF512, TF256, TF128>::size() >= 8ul) || IsNEONVec<TF128>::value> {};

// An instruction set's three vectors under one floating point model, each stamped Meta<S, T>: the native ones, trimd's
// fallback wrappers for the widths the set lacks, the scalar set's one vector for all three. Defined for the sets the
// build has, so a kernel TU that names another set's vectors outside its build guard fails at the name instead of
// compiling a narrower set's kernels under the TU's name. `laneWidths` are the lane kernels' vectors over the three,
// the ones a rig's instances stride by, zero where no kernel tiles the set.
template<InstructionSet S, trimd::FPModel M, FloatingPointType T = FloatingPointType::Float>
struct ISAVectors;

// The scalar set is the correctness fallback, not a production path: a block over trimd's 8- and 16-wide composites of
// its vector is the same arithmetic as two or four blocks over the vector itself, two inline levels deeper per
// operation, which its kernel TUs paid in compile memory (riglogic5-ljkn).
template<trimd::FPModel M>
struct ISAVectors<InstructionSet::Scalar, M> {
    using TF128 = trimd::scalar::T128<float, M, Meta<InstructionSet::Scalar>>;
    using TF256 = TF128;
    using TF512 = TF128;
    static constexpr LaneWidths laneWidths = LaneKernelTiles<TF512, TF256, TF128>::value
                                                 ? LaneWidths{static_cast<Lane>(WidestNativeVec<TF512, TF256, TF128>::size()),
                                                              static_cast<Lane>(TailVec<TF512, TF256, TF128>::size())}
                                                 : LaneWidths{0u, 0u};
};

template<trimd::FPModel M>
constexpr LaneWidths ISAVectors<InstructionSet::Scalar, M>::laneWidths;

#ifdef RL5_BUILD_WITH_SSE
template<trimd::FPModel M, FloatingPointType T>
struct ISAVectors<InstructionSet::SSE, M, T> {
    using TF128 = trimd::sse::TF128<M, 4, Meta<InstructionSet::SSE, T>>;
    using TF256 = trimd::fallback::T256<TF128>;
    using TF512 = trimd::fallback::T512<TF256>;
    static constexpr LaneWidths laneWidths = LaneKernelTiles<TF512, TF256, TF128>::value
                                                 ? LaneWidths{static_cast<Lane>(WidestNativeVec<TF512, TF256, TF128>::size()),
                                                              static_cast<Lane>(TailVec<TF512, TF256, TF128>::size())}
                                                 : LaneWidths{0u, 0u};
};

template<trimd::FPModel M, FloatingPointType T>
constexpr LaneWidths ISAVectors<InstructionSet::SSE, M, T>::laneWidths;
#endif  // RL5_BUILD_WITH_SSE

#ifdef RL5_BUILD_WITH_AVX
template<trimd::FPModel M>
struct ISAVectors<InstructionSet::AVX, M> {
    using TF128 = trimd::sse::TF128<M, 4, Meta<InstructionSet::AVX>>;
    using TF256 = trimd::avx::TF256<M, Meta<InstructionSet::AVX>>;
    using TF512 = trimd::fallback::T512<TF256>;
    static constexpr LaneWidths laneWidths = LaneKernelTiles<TF512, TF256, TF128>::value
                                                 ? LaneWidths{static_cast<Lane>(WidestNativeVec<TF512, TF256, TF128>::size()),
                                                              static_cast<Lane>(TailVec<TF512, TF256, TF128>::size())}
                                                 : LaneWidths{0u, 0u};
};

template<trimd::FPModel M>
constexpr LaneWidths ISAVectors<InstructionSet::AVX, M>::laneWidths;
#endif  // RL5_BUILD_WITH_AVX

#ifdef RL5_BUILD_WITH_AVX512
template<trimd::FPModel M>
struct ISAVectors<InstructionSet::AVX512, M> {
    using TF128 = trimd::sse::TF128<M, 4, Meta<InstructionSet::AVX512>>;
    using TF256 = trimd::avx::TF256<M, Meta<InstructionSet::AVX512>>;
    using TF512 = trimd::avx512::TF512<M, Meta<InstructionSet::AVX512>>;
    static constexpr LaneWidths laneWidths = LaneKernelTiles<TF512, TF256, TF128>::value
                                                 ? LaneWidths{static_cast<Lane>(WidestNativeVec<TF512, TF256, TF128>::size()),
                                                              static_cast<Lane>(TailVec<TF512, TF256, TF128>::size())}
                                                 : LaneWidths{0u, 0u};
};

template<trimd::FPModel M>
constexpr LaneWidths ISAVectors<InstructionSet::AVX512, M>::laneWidths;
#endif  // RL5_BUILD_WITH_AVX512

#ifdef RL5_BUILD_WITH_NEON
template<trimd::FPModel M>
struct ISAVectors<InstructionSet::NEON, M> {
    using TF128 = trimd::neon::TF128<M, 4, Meta<InstructionSet::NEON>>;
    using TF256 = trimd::fallback::T256<TF128>;
    using TF512 = trimd::fallback::T512<TF256>;
    static constexpr LaneWidths laneWidths = LaneKernelTiles<TF512, TF256, TF128>::value
                                                 ? LaneWidths{static_cast<Lane>(WidestNativeVec<TF512, TF256, TF128>::size()),
                                                              static_cast<Lane>(TailVec<TF512, TF256, TF128>::size())}
                                                 : LaneWidths{0u, 0u};
};

template<trimd::FPModel M>
constexpr LaneWidths ISAVectors<InstructionSet::NEON, M>::laneWidths;
#endif  // RL5_BUILD_WITH_NEON

// One T per instruction set (a kernel table, its factory, a width), indexed by the set `getActiveFeatures` resolved. A
// set's kernel TU defines its entry in every build, so a list of five links everywhere and no build guard is read here:
// a Precise entry of a set the build lacks is the next lower set's Precise entry (AVX512 to AVX to SSE to Scalar,
// NEON to Scalar); a Fast entry of a set the build lacks, or where the build has the regions off, is the set's own
// Precise entry. A family's local Jacobian kernels are no set's: one lane at a time in float over the scalar set's
// one-lane form, one definition per arm in a TU of its own under that arm's floating point region, whichever set
// evaluates; the Fast one is the Precise one where the build has the regions off.
template<typename T>
struct InstructionSets {
    T scalar;  // InstructionSet::Scalar
    T sse;     // InstructionSet::SSE
    T avx;     // InstructionSet::AVX
    T avx512;  // InstructionSet::AVX512
    T neon;    // InstructionSet::NEON

    // `Any` answers the scalar entry as a defensive default: getActiveFeatures never leaves it in ActiveFeatures.
    const T& operator[](InstructionSet instructionSet) const {
        switch (instructionSet) {
        case InstructionSet::SSE:
            return sse;
        case InstructionSet::AVX:
            return avx;
        case InstructionSet::AVX512:
            return avx512;
        case InstructionSet::NEON:
            return neon;
        case InstructionSet::Any:
        case InstructionSet::Scalar:
        default:
            return scalar;
        }
    }
};

// The lane kernels' vectors of each instruction set under the Precise model (the widths are alike under either), a set
// the build lacks answering the next lower set's as the kernel TUs do.
constexpr LaneWidths kScalarLaneWidths = ISAVectors<InstructionSet::Scalar, trimd::FPModel::Precise>::laneWidths;
#ifdef RL5_BUILD_WITH_SSE
constexpr LaneWidths kSSELaneWidths = ISAVectors<InstructionSet::SSE, trimd::FPModel::Precise>::laneWidths;
#else
constexpr LaneWidths kSSELaneWidths = kScalarLaneWidths;
#endif  // RL5_BUILD_WITH_SSE
#ifdef RL5_BUILD_WITH_AVX
constexpr LaneWidths kAVXLaneWidths = ISAVectors<InstructionSet::AVX, trimd::FPModel::Precise>::laneWidths;
#else
constexpr LaneWidths kAVXLaneWidths = kSSELaneWidths;
#endif  // RL5_BUILD_WITH_AVX
#ifdef RL5_BUILD_WITH_AVX512
constexpr LaneWidths kAVX512LaneWidths = ISAVectors<InstructionSet::AVX512, trimd::FPModel::Precise>::laneWidths;
#else
constexpr LaneWidths kAVX512LaneWidths = kAVXLaneWidths;
#endif  // RL5_BUILD_WITH_AVX512
#ifdef RL5_BUILD_WITH_NEON
constexpr LaneWidths kNEONLaneWidths = ISAVectors<InstructionSet::NEON, trimd::FPModel::Precise>::laneWidths;
#else
constexpr LaneWidths kNEONLaneWidths = kScalarLaneWidths;
#endif  // RL5_BUILD_WITH_NEON

constexpr InstructionSets<LaneWidths> kLaneWidths{kScalarLaneWidths,
                                                  kSSELaneWidths,
                                                  kAVXLaneWidths,
                                                  kAVX512LaneWidths,
                                                  kNEONLaneWidths};

inline LaneWidths laneWidthsOf(const ActiveFeatures& features) {
    return kLaneWidths[features.instructionSet];
}

// The lanes of each instruction set's three vectors (ISAVectors' TF512, TF256 and TF128) and whether trimd synthesizes
// the wider two from two of the next width down (IsSynthesizedWidth), in every build, a set the build lacks included.
struct VectorWidths {
    std::uint32_t lanes512;
    std::uint32_t lanes256;
    std::uint32_t lanes128;
    bool synthesized512;
    bool synthesized256;
};

constexpr InstructionSets<VectorWidths> kVectorWidths{VectorWidths{4u, 4u, 4u, false, false},
                                                      VectorWidths{16u, 8u, 4u, true, true},
                                                      VectorWidths{16u, 8u, 4u, true, false},
                                                      VectorWidths{16u, 8u, 4u, false, false},
                                                      VectorWidths{16u, 8u, 4u, true, true}};

template<typename TVectors>
constexpr bool vectorsAre(const VectorWidths& widths) {
    return (TVectors::TF512::size() == widths.lanes512) && (TVectors::TF256::size() == widths.lanes256) &&
           (TVectors::TF128::size() == widths.lanes128) &&
           (IsSynthesizedWidth<typename TVectors::TF512>::value == widths.synthesized512) &&
           (IsSynthesizedWidth<typename TVectors::TF256>::value == widths.synthesized256);
}

static_assert(vectorsAre<ISAVectors<InstructionSet::Scalar, trimd::FPModel::Precise>>(kVectorWidths.scalar),
              "the scalar set's vectors are its kVectorWidths entry");
#ifdef RL5_BUILD_WITH_SSE
static_assert(vectorsAre<ISAVectors<InstructionSet::SSE, trimd::FPModel::Precise>>(kVectorWidths.sse),
              "SSE's vectors are its kVectorWidths entry");
#endif  // RL5_BUILD_WITH_SSE
#ifdef RL5_BUILD_WITH_AVX
static_assert(vectorsAre<ISAVectors<InstructionSet::AVX, trimd::FPModel::Precise>>(kVectorWidths.avx),
              "AVX's vectors are its kVectorWidths entry");
#endif  // RL5_BUILD_WITH_AVX
#ifdef RL5_BUILD_WITH_AVX512
static_assert(vectorsAre<ISAVectors<InstructionSet::AVX512, trimd::FPModel::Precise>>(kVectorWidths.avx512),
              "AVX-512's vectors are its kVectorWidths entry");
#endif  // RL5_BUILD_WITH_AVX512
#ifdef RL5_BUILD_WITH_NEON
static_assert(vectorsAre<ISAVectors<InstructionSet::NEON, trimd::FPModel::Precise>>(kVectorWidths.neon),
              "NEON's vectors are its kVectorWidths entry");
#endif  // RL5_BUILD_WITH_NEON

}  // namespace rl5
