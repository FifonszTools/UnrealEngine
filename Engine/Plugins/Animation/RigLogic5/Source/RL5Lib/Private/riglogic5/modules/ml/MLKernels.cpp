// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/ml/MLKernels.h"

#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/Utils.h"

namespace rl5 {

namespace ml {

namespace {

// One instruction set's two arms.
struct KernelFactory {
    MLKernels (*precise)(FloatingPointType, bool, tdm::rot_seq);
    MLKernels (*fast)(FloatingPointType, bool, tdm::rot_seq);
};

constexpr InstructionSets<KernelFactory> kKernelFactories{KernelFactory{&ml::kernelsScalarPrecise, &ml::kernelsScalarFast},
                                                          KernelFactory{&ml::kernelsSSEPrecise, &ml::kernelsSSEFast},
                                                          KernelFactory{&ml::kernelsAVXPrecise, &ml::kernelsAVXFast},
                                                          KernelFactory{&ml::kernelsAVX512Precise, &ml::kernelsAVX512Fast},
                                                          KernelFactory{&ml::kernelsNEONPrecise, &ml::kernelsNEONFast}};

}  // namespace

}  // namespace ml

MLKernels kernelsOf(const ActiveFeatures& features, bool prefetch, tdm::rot_seq sequence) {
    const ml::KernelFactory& entry = ml::kKernelFactories[features.instructionSet];
    MLKernels kernels = armOf(features, entry.precise, entry.fast)(features.floatingPointType, prefetch, sequence);
#if defined(_MSC_VER) && !defined(__clang__)
    // MSVC 19.44 emits a separate broadcast per fused AVX-512 multiply-add and runs the contracted
    // tile 30-45 percent slower than the unfused one (kernel-strategies-research, the Joints module's
    // rule; unmeasured for this tile), so that pair takes the Precise tile under either arm.
    if (features.instructionSet == InstructionSet::AVX512) {
        kernels.evaluateNetworkLanes = entry.precise(features.floatingPointType, prefetch, sequence).evaluateNetworkLanes;
    }
#endif
    return kernels;
}

}  // namespace rl5
