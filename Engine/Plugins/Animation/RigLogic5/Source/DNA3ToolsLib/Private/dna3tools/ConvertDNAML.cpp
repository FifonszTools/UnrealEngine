// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// Legacy-DNA -> dna3::Fragment MachineLearnedBehavior import. The export is a
// TU of its own (ConvertDNAMLExport.cpp): in one object the two exceed the
// COFF section limit under MSVC v140 Debug.

#include "dna3tools/DNAConversion.h"
#include "dna3tools/Loss.h"
#include "dna3tools/MergeGuard.h"
#include "dna3tools/ReportAccess.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Views.h>
#include <dna3/types/Aliases.h>

#include <arrayview/ArrayView.h>

#include <n2io/Macros.h>

#include <pma/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

dna3::MLActivationFunctionType activationFunctionToDNA3(dna::ActivationFunction v) {
    switch (v) {
    case dna::ActivationFunction::linear:
        return dna3::MLActivationFunctionType::Linear;
    case dna::ActivationFunction::relu:
        return dna3::MLActivationFunctionType::ReLU;
    case dna::ActivationFunction::leakyrelu:
        return dna3::MLActivationFunctionType::LeakyReLU;
    case dna::ActivationFunction::tanh:
        return dna3::MLActivationFunctionType::Tanh;
    case dna::ActivationFunction::sigmoid:
        return dna3::MLActivationFunctionType::Sigmoid;
    }
    return dna3::MLActivationFunctionType::Invalid;
}

dna3::MLOperationType mlOperationTypeFromExt(dna::MachineLearnedBehaviorOperationType v) {
    switch (v) {
    case dna::MachineLearnedBehaviorOperationType::Gather:
        return dna3::MLOperationType::Gather;
    case dna::MachineLearnedBehaviorOperationType::MLP:
        return dna3::MLOperationType::Network;
    case dna::MachineLearnedBehaviorOperationType::WeightedSum:
        return dna3::MLOperationType::WeightedSum;
    case dna::MachineLearnedBehaviorOperationType::Scatter:
        return dna3::MLOperationType::ControlScatter;
    case dna::MachineLearnedBehaviorOperationType::Unspecified:
    default:
        return dna3::MLOperationType::Invalid;
    }
}

bool isLegacyMirror(const dna::MachineLearnedBehaviorReader& legacy,
                    const dna::MachineLearnedBehaviorExtReader& ext,
                    std::uint16_t numLODs) {
    const std::uint16_t numNets = legacy.getNeuralNetworkCount();
    if (ext.getMLTypeCount() != 1u || ext.getMLOperationSetCount(0u) != 3u) {
        return false;
    }
    for (std::uint16_t S = 0; S < 3u; ++S) {
        if (ext.getMLOperationCount(0u, S) != numNets) {
            return false;
        }
    }
    auto dependsOnOnly = [&](std::uint16_t S, std::uint16_t O, std::uint16_t depSet, std::uint16_t depOp) -> bool {
        const auto ds = ext.getMLOperationDependencyOperationSetIndices(0u, S, O);
        const auto dops = ext.getMLOperationDependencyOperationIndices(0u, S, O);
        return ds.size() == 1u && dops.size() == 1u && ds[0] == depSet && dops[0] == depOp;
    };
    auto sameList = [](av::ConstArrayView<std::uint16_t> a, av::ConstArrayView<std::uint16_t> b) -> bool {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t k = 0; k < a.size(); ++k) {
            if (a[k] != b[k]) {
                return false;
            }
        }
        return true;
    };
    auto carries = [&](std::uint16_t S, std::uint16_t O, av::ConstArrayView<std::uint16_t> list) -> bool {
        const auto p = ext.getMLOperationParameters(0u, S, O);
        if (p.size() != list.size()) {
            return false;
        }
        for (std::size_t k = 0; k < p.size(); ++k) {
            if (p[k] != list[k]) {
                return false;
            }
        }
        return true;
    };
    for (std::uint16_t L = 0; L < numLODs; ++L) {
        const auto nets = legacy.getNeuralNetworkIndicesForLOD(L);
        for (std::uint16_t S = 0; S < 3u; ++S) {
            if (!sameList(ext.getMLOperationIndicesForLOD(0u, S, L), nets)) {
                return false;
            }
        }
    }
    for (std::uint16_t n = 0; n < numNets; ++n) {
        const auto mlp = ext.getMLOperationParameters(0u, 1u, n);
        const bool chain = ext.getMLOperationType(0u, 0u, n) == dna::MachineLearnedBehaviorOperationType::Gather &&
                           ext.getMLOperationType(0u, 1u, n) == dna::MachineLearnedBehaviorOperationType::MLP &&
                           ext.getMLOperationType(0u, 2u, n) == dna::MachineLearnedBehaviorOperationType::Scatter &&
                           ext.getMLOperationDependencyOperationSetIndices(0u, 0u, n).size() == 0u &&
                           carries(0u, n, legacy.getNeuralNetworkInputIndices(n)) && mlp.size() == 1u && mlp[0] == n &&
                           dependsOnOnly(1u, n, 0u, n) && dependsOnOnly(2u, n, 1u, n) &&
                           carries(2u, n, legacy.getNeuralNetworkOutputIndices(n));
        if (!chain) {
            return false;
        }
    }
    return true;
}

std::uint16_t numAttrsFromRotationType(std::uint16_t rotationType) {
    // translation Vector (3) + rotation (Euler=3 or Quaternion=4) + scale Vector (3)
    const auto isQuat = (rotationType == static_cast<std::uint16_t>(dna::RotationRepresentation::Quaternion));
    return static_cast<std::uint16_t>(3u + (isQuat ? 4u : 3u) + 3u);
}

dna3::JointAttribute jointAttributeFromModular(std::uint16_t slot, std::uint16_t rotationType) {
    const auto isQuat = (rotationType == static_cast<std::uint16_t>(dna::RotationRepresentation::Quaternion));
    if (slot < 3u) {
        return static_cast<dna3::JointAttribute>(static_cast<std::uint16_t>(dna3::JointAttribute::TranslationX) + slot);
    }
    const std::uint16_t rotBase = 3u;
    const std::uint16_t numRots = isQuat ? 4u : 3u;
    if (slot < rotBase + numRots) {
        const std::uint16_t rotSlot = static_cast<std::uint16_t>(slot - rotBase);
        // Euler: slots 3,4,5 -> EulerX/Y/Z.
        // Quaternion: slots 3,4,5,6 -> QuaternionX/Y/Z/W (riglogic XYZW order).
        const auto familyX = isQuat ? dna3::JointAttribute::QuaternionX : dna3::JointAttribute::EulerX;
        return static_cast<dna3::JointAttribute>(static_cast<std::uint16_t>(familyX) + rotSlot);
    }
    const std::uint16_t scaleSlot = static_cast<std::uint16_t>(slot - (rotBase + numRots));
    return static_cast<dna3::JointAttribute>(static_cast<std::uint16_t>(dna3::JointAttribute::ScaleX) + scaleSlot);
}

std::uint16_t mlJointsRotationTypeOf(const dna::MachineLearnedBehaviorExtReader& reader) {
    const auto keys = reader.getMLJointsParameterKeys();
    const auto values = reader.getMLJointsParameterValues();
    for (std::size_t i = 0; i < keys.size() && i < values.size(); ++i) {
        if (keys[i] != static_cast<std::uint16_t>(dna::MachineLearnedBehaviorParameterKey::JointRotationType)) {
            continue;
        }
        if (values[i] == static_cast<std::uint16_t>(dna::RotationRepresentation::EulerAngles) ||
            values[i] == static_cast<std::uint16_t>(dna::RotationRepresentation::Quaternion)) {
            return values[i];
        }
    }
    return static_cast<std::uint16_t>(dna::RotationRepresentation::EulerAngles);
}

namespace {

// A legacy rotation-sign key value as the evaluator reads it: 1 is
// positive, anything else negative.
tdm::rot_dir rotationSignFromLegacy(std::uint16_t value) {
    return value == 1u ? tdm::rot_dir::positive : tdm::rot_dir::negative;
}

// Which legacy ML controls a scatter writes, an ML joints entry pairs with a
// joint in range, and a consumer outside the ML layer names (the runtime
// buffer is [raw | psd | ml | rbf]; `scatterWrittenRt` spans all of it,
// the other three index the ml range).
struct LegacyMLControlRoles {
    pma::Vector<std::uint8_t> scatterWrittenRt;
    pma::Vector<std::uint8_t> paired;
    pma::Vector<std::uint8_t> referenced;

    explicit LegacyMLControlRoles(const pma::PolyAllocator<char>& alloc) :
        scatterWrittenRt{alloc},
        paired{alloc},
        referenced{alloc} {
    }
};

LegacyMLControlRoles legacyMLControlRolesOf(const dna::Reader& reader, const pma::PolyAllocator<char>& alloc) {
    const std::uint16_t numRaws = reader.getRawControlCount();
    const std::uint16_t numPSDs = reader.getPSDCount();
    const std::uint16_t numMLs = reader.getMLControlCount();
    const std::uint16_t numRBFs = reader.getRBFPoseControlCount();
    const std::uint16_t mlBase = static_cast<std::uint16_t>(numRaws + numPSDs);
    const std::uint16_t mlEnd = static_cast<std::uint16_t>(mlBase + numMLs);
    const std::uint16_t total = static_cast<std::uint16_t>(mlEnd + numRBFs);
    LegacyMLControlRoles roles{alloc};
    roles.scatterWrittenRt.assign(total, std::uint8_t{0});
    roles.paired.assign(numMLs, std::uint8_t{0});
    roles.referenced.assign(numMLs, std::uint8_t{0});
    auto markMl = [&](pma::Vector<std::uint8_t>& flags, std::uint16_t rt) {
        if (rt >= mlBase && rt < mlEnd) {
            flags[static_cast<std::size_t>(rt - mlBase)] = 1u;
        }
    };
    auto markWritten = [&](std::uint32_t rt) {
        if (rt < total) {
            roles.scatterWrittenRt[rt] = 1u;
        }
    };
    const std::uint16_t numNets = reader.getNeuralNetworkCount();
    for (std::uint16_t n = 0; n < numNets; ++n) {
        for (const auto rt : reader.getNeuralNetworkOutputIndices(n)) {
            markWritten(rt);
        }
        for (const auto rt : reader.getNeuralNetworkInputIndices(n)) {
            markMl(roles.referenced, rt);
        }
    }
    for (std::uint16_t T = 0; T < reader.getMLTypeCount(); ++T) {
        for (std::uint16_t S = 0; S < reader.getMLOperationSetCount(T); ++S) {
            for (std::uint16_t O = 0; O < reader.getMLOperationCount(T, S); ++O) {
                const auto type = reader.getMLOperationType(T, S, O);
                if (type == dna::MachineLearnedBehaviorOperationType::Scatter) {
                    for (const auto rt : reader.getMLOperationParameters(T, S, O)) {
                        markWritten(rt);
                    }
                } else if (type == dna::MachineLearnedBehaviorOperationType::Gather) {
                    for (const auto rt : reader.getMLOperationParameters(T, S, O)) {
                        if (rt < total) {
                            markMl(roles.referenced, static_cast<std::uint16_t>(rt));
                        }
                    }
                }
            }
        }
    }
    {
        const std::uint16_t numAttrs = numAttrsFromRotationType(mlJointsRotationTypeOf(reader));
        const auto inputs = reader.getMLJointsInputIndices();
        const auto outputs = reader.getMLJointsOutputIndices();
        const std::size_t numPairs = inputs.size() < outputs.size() ? inputs.size() : outputs.size();
        const std::uint16_t numJoints = reader.getJointCount();
        for (std::size_t i = 0; i < numPairs; ++i) {
            if (static_cast<std::uint16_t>(outputs[i] / numAttrs) < numJoints) {
                markMl(roles.paired, inputs[i]);
            }
        }
    }
    for (std::uint16_t g = 0; g < reader.getJointGroupCount(); ++g) {
        for (const auto rt : reader.getJointGroupInputIndices(g)) {
            markMl(roles.referenced, rt);
        }
    }
    for (const auto rt : reader.getBlendShapeChannelInputIndices()) {
        markMl(roles.referenced, rt);
    }
    for (const auto rt : reader.getAnimatedMapInputIndices()) {
        markMl(roles.referenced, rt);
    }
    for (const auto rt : reader.getPSDRowIndices()) {
        markMl(roles.referenced, rt);
    }
    for (const auto rt : reader.getPSDColumnIndices()) {
        markMl(roles.referenced, rt);
    }
    for (std::uint16_t p = 0; p < reader.getRBFPoseCount(); ++p) {
        for (const auto rt : reader.getRBFPoseInputControlIndices(p)) {
            markMl(roles.referenced, rt);
        }
        for (const auto rt : reader.getRBFPoseOutputControlIndices(p)) {
            markMl(roles.referenced, rt);
        }
    }
    return roles;
}

}  // namespace

const char* legacyAttributeTag(dna3::JointAttribute attr) {
    switch (attr) {
    case dna3::JointAttribute::TranslationX:
        return "tx";
    case dna3::JointAttribute::TranslationY:
        return "ty";
    case dna3::JointAttribute::TranslationZ:
        return "tz";
    case dna3::JointAttribute::EulerX:
        return "rx";
    case dna3::JointAttribute::EulerY:
        return "ry";
    case dna3::JointAttribute::EulerZ:
        return "rz";
    case dna3::JointAttribute::QuaternionX:
        return "qx";
    case dna3::JointAttribute::QuaternionY:
        return "qy";
    case dna3::JointAttribute::QuaternionZ:
        return "qz";
    case dna3::JointAttribute::QuaternionW:
        return "qw";
    case dna3::JointAttribute::ScaleX:
        return "sx";
    case dna3::JointAttribute::ScaleY:
        return "sy";
    case dna3::JointAttribute::ScaleZ:
        return "sz";
    case dna3::JointAttribute::Invalid:
    default:
        return "";
    }
}

ActivityByPid controlActivityOver(const dna3::Fragment& fragment, std::uint16_t numLODs, const pma::PolyAllocator<char>& alloc) {
    ActivityByPid out{alloc};
    for (n2io::UnitId chunk = 0u; chunk < chunkSpanOf(fragment); ++chunk) {
        const auto raw = fragment.rawControls(chunk).ids();
        const auto rawActivity = activityOf(fragment, dna3::units::rawControlIdTable, chunk, numLODs, alloc);
        for (std::uint32_t i = 0; i < raw.length(); ++i)
            out.insert(raw[i], rawActivity);
        const auto psd = fragment.psdControls(chunk).ids();
        const auto psdActivity = activityOf(fragment, dna3::units::psdControlIdTable, chunk, numLODs, alloc);
        for (std::uint32_t i = 0; i < psd.length(); ++i)
            out.insert(psd[i], psdActivity);
        const auto ml = fragment.mlControls(chunk).ids();
        const auto mlActivity = activityOf(fragment, dna3::units::mlControlIdTable, chunk, numLODs, alloc);
        for (std::uint32_t i = 0; i < ml.length(); ++i)
            out.insert(ml[i], mlActivity);
        const auto rbf = fragment.rbfControls(chunk).ids();
        const auto rbfActivity = activityOf(fragment, dna3::units::rbfControlIdTable, chunk, numLODs, alloc);
        for (std::uint32_t i = 0; i < rbf.length(); ++i)
            out.insert(rbf[i], rbfActivity);
    }
    return out;
}

pma::Vector<std::uint8_t> fusedMLControlsOf(const dna::Reader& reader,
                                            const dna3::Fragment& fragment,
                                            const pma::PolyAllocator<char>& alloc) {
    const auto roles = legacyMLControlRolesOf(reader, alloc);
    const std::uint16_t mlBase = static_cast<std::uint16_t>(reader.getRawControlCount() + reader.getPSDCount());
    const auto carried =
        gatherNameToPidAcrossLods([&](std::uint32_t L) { return fragment.mlControls(L); }, chunkSpanOf(fragment), alloc);
    pma::Vector<std::uint8_t> fused(roles.paired.size(), std::uint8_t{0}, alloc);
    for (std::size_t i = 0; i < fused.size(); ++i) {
        const std::size_t rt = mlBase + i;
        const bool written = rt < roles.scatterWrittenRt.size() && roles.scatterWrittenRt[rt] != 0u;
        const auto name = reader.getMLControlName(static_cast<std::uint16_t>(i));
        const bool carriedByName = carried.count(impl::makeString(name.data(), name.size(), alloc)) != 0u;
        fused[i] = (written && roles.paired[i] != 0u && roles.referenced[i] == 0u && !carriedByName) ? 1u : 0u;
    }
    return fused;
}

bool mlOperationIndexWidthGate(const dna::Reader& reader) {
    for (std::uint16_t T = 0; T < reader.getMLTypeCount(); ++T) {
        for (std::uint16_t S = 0; S < reader.getMLOperationSetCount(T); ++S) {
            for (std::uint16_t O = 0; O < reader.getMLOperationCount(T, S); ++O) {
                const auto type = reader.getMLOperationType(T, S, O);
                const auto params = reader.getMLOperationParameters(T, S, O);
                std::size_t indices = 0;
                const char* indexKind = "";
                if (type == dna::MachineLearnedBehaviorOperationType::Gather ||
                    type == dna::MachineLearnedBehaviorOperationType::Scatter) {
                    indices = params.size();
                    indexKind = "control";
                } else if (type == dna::MachineLearnedBehaviorOperationType::MLP) {
                    indices = params.size() != 0u ? 1u : 0u;
                    indexKind = "network";
                }
                for (std::size_t k = 0; k < indices; ++k) {
                    if (params[k] <= 0xFFFFu) {
                        continue;
                    }
                    std::fprintf(stderr,
                                 "importDNABytes: parameter %zu of ML operation %u of set %u (ML type %u) is %u, "
                                 "past the 16-bit %s index of the runtime; the import refuses\n",
                                 k,
                                 static_cast<unsigned>(O),
                                 static_cast<unsigned>(S),
                                 static_cast<unsigned>(T),
                                 static_cast<unsigned>(params[k]),
                                 indexKind);
                    return false;
                }
            }
        }
    }
    return true;
}

bool mlJointsRotationTypeGate(const dna::Reader& reader, const pma::PolyAllocator<char>& alloc) {
    if (mlJointsRotationTypeOf(reader) != static_cast<std::uint16_t>(dna::RotationRepresentation::Quaternion)) {
        return true;
    }
    // The entries the import stores: the first min(inputs, outputs) pairs
    // whose output names a joint in range and whose input a scatter writes.
    const auto roles = legacyMLControlRolesOf(reader, alloc);
    const std::uint16_t numAttrs = numAttrsFromRotationType(static_cast<std::uint16_t>(dna::RotationRepresentation::Quaternion));
    const auto inputs = reader.getMLJointsInputIndices();
    const auto outputs = reader.getMLJointsOutputIndices();
    const std::size_t paired = inputs.size() < outputs.size() ? inputs.size() : outputs.size();
    for (std::size_t i = 0; i < paired; ++i) {
        const std::uint16_t slot = static_cast<std::uint16_t>(outputs[i] % numAttrs);
        const std::uint16_t joint = static_cast<std::uint16_t>(outputs[i] / numAttrs);
        const bool written = inputs[i] < roles.scatterWrittenRt.size() && roles.scatterWrittenRt[inputs[i]] != 0u;
        if (written && slot >= 3u && slot < 7u && joint < reader.getJointCount()) {
            return true;
        }
    }
    std::fprintf(stderr,
                 "importDNABytes: the ML joint module is Quaternion-typed but drives no rotation output; DNA3 "
                 "keeps a module's rotation type only through its rotation outputs; the import refuses\n");
    return false;
}

bool mlScatterQuaternionQuadGate(const dna::Reader& reader, const pma::PolyAllocator<char>& alloc) {
    if (mlJointsRotationTypeOf(reader) != static_cast<std::uint16_t>(dna::RotationRepresentation::Quaternion)) {
        return true;
    }
    const std::uint16_t numAttrs = numAttrsFromRotationType(static_cast<std::uint16_t>(dna::RotationRepresentation::Quaternion));
    const std::uint16_t numJoints = reader.getJointCount();
    const std::size_t bufferLength = static_cast<std::size_t>(reader.getRawControlCount()) + reader.getPSDCount() +
                                     reader.getMLControlCount() + reader.getRBFPoseControlCount();
    const auto inputs = reader.getMLJointsInputIndices();
    const auto outputs = reader.getMLJointsOutputIndices();
    const std::size_t paired = std::min(inputs.size(), outputs.size());
    // Per runtime-buffer index, the entries pairing it to a quaternion
    // attribute of a joint in range: `firstEntryOf[rt]`, then `nextEntry`.
    const std::uint32_t kNone = 0xFFFFFFFFu;
    pma::Vector<std::uint32_t> firstEntryOf(bufferLength, kNone, alloc);
    pma::Vector<std::uint32_t> nextEntry(paired, kNone, alloc);
    for (std::size_t i = 0; i < paired; ++i) {
        const std::uint16_t slot = static_cast<std::uint16_t>(outputs[i] % numAttrs);
        if (slot < 3u || slot >= 7u || outputs[i] / numAttrs >= numJoints || inputs[i] >= bufferLength) {
            continue;
        }
        nextEntry[i] = firstEntryOf[inputs[i]];
        firstEntryOf[inputs[i]] = static_cast<std::uint32_t>(i);
    }
    // The outputs the MLP at hand writes, in the legacy evaluator's order.
    struct Written {
        std::uint16_t set;
        std::uint16_t op;
        std::uint32_t control;
    };
    auto written = impl::makeVec<Written>(alloc);
    // Per joint, the first and last position of those outputs onto its
    // quad; `quadJoints` lists the joints they reach.
    pma::Vector<std::uint32_t> firstRowOf(numJoints, kNone, alloc);
    pma::Vector<std::uint32_t> lastRowOf(numJoints, kNone, alloc);
    auto quadJoints = impl::makeVec<std::uint16_t>(alloc);
    const std::uint16_t numLODs = reader.getLODCount();
    auto listedAt = [&](std::uint16_t T, std::uint16_t set, std::uint16_t op, std::uint16_t L) {
        const auto listed = reader.getMLOperationIndicesForLOD(T, set, L);
        return std::find(listed.begin(), listed.end(), op) != listed.end();
    };
    for (std::uint16_t T = 0; T < reader.getMLTypeCount(); ++T) {
        const std::uint16_t numSets = reader.getMLOperationSetCount(T);
        for (std::uint16_t S = 0; S < numSets; ++S) {
            for (std::uint16_t O = 0; O < reader.getMLOperationCount(T, S); ++O) {
                if (reader.getMLOperationType(T, S, O) != dna::MachineLearnedBehaviorOperationType::MLP) {
                    continue;
                }
                written.clear();
                visitConcatenatedScatters(reader, T, S, O, [&](std::uint16_t set, std::uint16_t op, std::uint32_t) {
                    for (const auto control : reader.getMLOperationParameters(T, set, op)) {
                        if (written.size() >= kMLOutputPositionSpan) {
                            return;
                        }
                        written.push_back(Written{set, op, control});
                    }
                });
                for (const auto joint : quadJoints) {
                    firstRowOf[joint] = kNone;
                    lastRowOf[joint] = kNone;
                }
                quadJoints.clear();
                for (std::size_t k = 0; k < written.size(); ++k) {
                    if (written[k].control >= bufferLength) {
                        continue;
                    }
                    for (std::uint32_t i = firstEntryOf[written[k].control]; i != kNone; i = nextEntry[i]) {
                        const std::uint16_t joint = static_cast<std::uint16_t>(outputs[i] / numAttrs);
                        if (firstRowOf[joint] == kNone) {
                            firstRowOf[joint] = static_cast<std::uint32_t>(k);
                            quadJoints.push_back(joint);
                        }
                        lastRowOf[joint] = static_cast<std::uint32_t>(k);
                    }
                }
                if (quadJoints.empty()) {
                    continue;
                }
                auto computedAt = [&](std::uint16_t L) {
                    if (listedAt(T, S, O, L)) {
                        return true;
                    }
                    for (std::size_t k = 0; k < written.size(); ++k) {
                        if (k != 0u && written[k].set == written[k - 1u].set && written[k].op == written[k - 1u].op) {
                            continue;
                        }
                        if (listedAt(T, written[k].set, written[k].op, L)) {
                            return true;
                        }
                    }
                    return false;
                };
                for (std::uint16_t L = 0; L < numLODs; ++L) {
                    if (!computedAt(L)) {
                        continue;
                    }
                    const std::size_t rows = mlpOutputRowsAtLod(reader, T, S, O, L, written.size());
                    for (const auto joint : quadJoints) {
                        if (firstRowOf[joint] >= rows || lastRowOf[joint] < rows) {
                            continue;
                        }
                        std::size_t quadRows = 0;
                        std::size_t computed = 0;
                        for (std::size_t k = 0; k < written.size(); ++k) {
                            if (written[k].control >= bufferLength) {
                                continue;
                            }
                            for (std::uint32_t i = firstEntryOf[written[k].control]; i != kNone; i = nextEntry[i]) {
                                if (outputs[i] / numAttrs != joint) {
                                    continue;
                                }
                                ++quadRows;
                                computed += k < rows ? 1u : 0u;
                            }
                        }
                        const auto jointName = reader.getJointName(joint);
                        std::fprintf(stderr,
                                     "importDNABytes: the row prefix of ML operation %u of set %u (ML type %u), "
                                     "an MLP, at LOD %u computes %zu of the %zu quaternion rows its scatters write for joint "
                                     "%u (%.*s); a rotation's elements are computed together or not at all; the import "
                                     "refuses\n",
                                     static_cast<unsigned>(O),
                                     static_cast<unsigned>(S),
                                     static_cast<unsigned>(T),
                                     static_cast<unsigned>(L),
                                     computed,
                                     quadRows,
                                     static_cast<unsigned>(joint),
                                     static_cast<int>(jointName.size()),
                                     jointName.data());
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

bool mlJointsPairingGate(const dna::Reader& reader,
                         const dna3::Fragment& fragment,
                         std::uint16_t numLODs,
                         const pma::PolyAllocator<char>& alloc) {
    const dna::MachineLearnedBehaviorReader& legacy = reader;
    const dna::MachineLearnedBehaviorExtReader& ext = reader;
    const dna::DefinitionReader& def = reader;
    const std::uint16_t numAttrs = numAttrsFromRotationType(mlJointsRotationTypeOf(ext));
    const auto roles = legacyMLControlRolesOf(reader, alloc);
    const auto resolvedJoints = resolveExistingPids(
        fragment,
        Format::DNA,
        dna3::objects::Joint,
        [&](std::uint32_t L) { return fragment.joints(L); },
        def.getJointCount(),
        [&](std::uint16_t i) { return def.getJointName(i); },
        alloc);
    const bool isLegacyMode = ext.getMLTypeCount() == 0u || isLegacyMirror(legacy, ext, numLODs);
    const std::uint16_t numNets = legacy.getNeuralNetworkCount();
    const auto inputs = ext.getMLJointsInputIndices();
    const auto outputs = ext.getMLJointsOutputIndices();
    const std::size_t numEntries = std::min(inputs.size(), outputs.size());
    for (std::size_t i = 0; i < numEntries; ++i) {
        const std::uint16_t ctrlIdx = inputs[i];
        const std::uint16_t jointGlobalIdx = static_cast<std::uint16_t>(outputs[i] / numAttrs);
        if (jointGlobalIdx >= resolvedJoints.size() || !(resolvedJoints[jointGlobalIdx] == n2io::PersistentId{}) ||
            ctrlIdx >= roles.scatterWrittenRt.size() || roles.scatterWrittenRt[ctrlIdx] == 0u) {
            continue;
        }
        // The scatter writing the input and the output's position in it.
        char scatterName[32] = "";
        std::size_t position = 0;
        bool found = false;
        if (isLegacyMode) {
            for (std::uint16_t n = 0; n < numNets && !found; ++n) {
                const auto netOutputs = legacy.getNeuralNetworkOutputIndices(n);
                for (std::size_t k = 0; k < netOutputs.size() && !found; ++k) {
                    if (netOutputs[k] == ctrlIdx) {
                        std::snprintf(scatterName, sizeof(scatterName), "scatter_%u", n);
                        position = k;
                        found = true;
                    }
                }
            }
        } else {
            for (std::uint16_t T = 0; T < ext.getMLTypeCount() && !found; ++T) {
                for (std::uint16_t S = 0; S < ext.getMLOperationSetCount(T) && !found; ++S) {
                    for (std::uint16_t O = 0; O < ext.getMLOperationCount(T, S) && !found; ++O) {
                        if (ext.getMLOperationType(T, S, O) != dna::MachineLearnedBehaviorOperationType::Scatter) {
                            continue;
                        }
                        const auto opOutputs = ext.getMLOperationParameters(T, S, O);
                        for (std::size_t k = 0; k < opOutputs.size() && !found; ++k) {
                            if (opOutputs[k] == ctrlIdx) {
                                std::snprintf(scatterName, sizeof(scatterName), "scatter_%u_%u", S, O);
                                position = k;
                                found = true;
                            }
                        }
                    }
                }
            }
        }
        const auto jointName = def.getJointName(jointGlobalIdx);
        std::fprintf(stderr,
                     "importDNABytes: ML joint pairing of output %u of scatter %s names joint %u (%.*s), "
                     "which resolves to no joint of the fragment; the import refuses\n",
                     static_cast<unsigned>(position),
                     scatterName,
                     static_cast<unsigned>(jointGlobalIdx),
                     static_cast<int>(jointName.size()),
                     jointName.data());
        return false;
    }
    return true;
}

bool dnaMLBehaviorToDNA3(const dna::Reader& reader,
                         std::uint16_t numLODs,
                         std::uint16_t numMeshes,
                         dna3::Fragment& fragment,
                         Report& report,
                         const pma::PolyAllocator<char>& alloc) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const dna::MachineLearnedBehaviorReader& legacy = reader;
    const dna::MachineLearnedBehaviorExtReader& ext = reader;
    const dna::DefinitionReader& def = reader;
    const dna::BehaviorReader& behavior = reader;

    // Read-only lookups go through the const view: the mutable typed accessors
    // auto-create units, stranding empty units at every queried LOD.
    const dna3::Fragment& cfrag = fragment;
    const std::uint16_t numMLControls = legacy.getMLControlCount();
    const std::uint16_t numNets = legacy.getNeuralNetworkCount();
    // The gate must also consult the EXT surface: a pure-ext op graph (e.g.
    // Gather -> WeightedSum -> Scatter over raw controls) and a
    // joints-only mapping both carry NO legacy counts, and keying on the
    // legacy surface alone silently drops the whole ML layer.
    if (numMLControls == 0u && numNets == 0u && ext.getMLTypeCount() == 0u && ext.getMLJointsInputIndices().size() == 0u) {
        return true;
    }
    if (!mlJointsPairingGate(reader, cfrag, numLODs, alloc)) {
        return false;
    }
    // Legacy ML uint16 I/O indices address the concatenated runtime control
    // buffer [raw | psd | ml | rbf] (RigLogic convention); resolve via flat
    // DNA-order PID lists per flavor (index == DNA control index; a fused
    // ML slot reads null).
    const std::uint16_t numRawControls = def.getRawControlCount();
    const std::uint16_t numPSDControls = behavior.getPSDCount();
    const std::uint16_t mlRangeStart = static_cast<std::uint16_t>(numRawControls + numPSDControls);
    const std::uint16_t mlRangeEnd = static_cast<std::uint16_t>(mlRangeStart + numMLControls);
    const auto rawGather = rawControlOrderOf(cfrag, Format::DNA, alloc);
    const auto psdGather = psdControlOrderOf(cfrag, Format::DNA, alloc);
    const auto mlGather = mlControlOrderOf(cfrag, Format::DNA, alloc);
    const auto rbfGather = rbfControlOrderOf(cfrag, Format::DNA, alloc);
    const std::uint16_t rbfRangeEnd = static_cast<std::uint16_t>(mlRangeEnd + rbfGather.size());
    const auto roles = legacyMLControlRolesOf(reader, alloc);

    const std::uint16_t numMLTypes = ext.getMLTypeCount();
    const bool isLegacyMode = (numMLTypes == 0u) || isLegacyMirror(legacy, ext, numLODs);
    // Legacy path synthesizes Gather/Network/Scatter chains; real-Ext mode
    // decodes MLOperation.parameters into the configuration rows.

    // DNA joint g -> pid via the pairing (name first, leftovers by
    // ordinal) - exact on fresh imports, correct on merges where the formats
    // spell or order joints differently.
    const auto resolvedJoints = resolveExistingPids(
        cfrag,
        Format::DNA,
        dna3::objects::Joint,
        [&](std::uint32_t L) { return cfrag.joints(L); },
        def.getJointCount(),
        [&](std::uint16_t i) { return def.getJointName(i); },
        alloc);

    // ML joints Ext data is global across LODs.
    const auto mljInputIndices = ext.getMLJointsInputIndices();
    const auto mljOutputIndices = ext.getMLJointsOutputIndices();
    const auto mljParamKeys = ext.getMLJointsParameterKeys();
    const auto mljParamValues = ext.getMLJointsParameterValues();

    // Round-trip must not synthesize absent keys: returns -1 sentinel (real
    // Ext values are enum ordinals < 10, no collision).
    auto lookupOpt = [&](dna::MachineLearnedBehaviorParameterKey k) -> std::int32_t {
        for (std::size_t i = 0; i < mljParamKeys.size() && i < mljParamValues.size(); ++i) {
            if (mljParamKeys[i] == static_cast<std::uint16_t>(k))
                return static_cast<std::int32_t>(mljParamValues[i]);
        }
        return -1;
    };
    const std::uint16_t mljRotType = mlJointsRotationTypeOf(ext);
    const std::int32_t mljCoordX = lookupOpt(dna::MachineLearnedBehaviorParameterKey::JointCoordinateSystemAxisX);
    const std::int32_t mljCoordY = lookupOpt(dna::MachineLearnedBehaviorParameterKey::JointCoordinateSystemAxisY);
    const std::int32_t mljCoordZ = lookupOpt(dna::MachineLearnedBehaviorParameterKey::JointCoordinateSystemAxisZ);
    const std::int32_t mljRotSignX = lookupOpt(dna::MachineLearnedBehaviorParameterKey::JointRotationSignAxisX);
    const std::int32_t mljRotSignY = lookupOpt(dna::MachineLearnedBehaviorParameterKey::JointRotationSignAxisY);
    const std::int32_t mljRotSignZ = lookupOpt(dna::MachineLearnedBehaviorParameterKey::JointRotationSignAxisZ);
    const std::int32_t mljRotSeq = lookupOpt(dna::MachineLearnedBehaviorParameterKey::JointRotationSequence);
    const std::uint16_t numAttrs = numAttrsFromRotationType(mljRotType);
    // The per-op convention: the legacy rig-wide values when all seven keys
    // are present. The legacy evaluator treats an incomplete set as "no
    // change of basis" - the network's outputs are read in the rig's own
    // convention - so the ops take the descriptor's convention then (every
    // present key included: the evaluator ignores them too).
    const bool conventionComplete = mljCoordX >= 0 && mljCoordY >= 0 && mljCoordZ >= 0 && mljRotSignX >= 0 && mljRotSignY >= 0 &&
                                    mljRotSignZ >= 0 && mljRotSeq >= 0;
    tdm::coord_sys conventionCoords = reader.getCoordinateSystem();
    tdm::rot_sign conventionSigns = reader.getRotationSign();
    tdm::rot_seq conventionSequence = reader.getRotationSequence();
    if (conventionComplete) {
        conventionCoords.x = static_cast<tdm::axis_dir>(mljCoordX);
        conventionCoords.y = static_cast<tdm::axis_dir>(mljCoordY);
        conventionCoords.z = static_cast<tdm::axis_dir>(mljCoordZ);
        conventionSigns.x = rotationSignFromLegacy(static_cast<std::uint16_t>(mljRotSignX));
        conventionSigns.y = rotationSignFromLegacy(static_cast<std::uint16_t>(mljRotSignY));
        conventionSigns.z = rotationSignFromLegacy(static_cast<std::uint16_t>(mljRotSignZ));
        conventionSequence = static_cast<tdm::rot_seq>(mljRotSeq);
    }
    const dna3::TranslationMeasure conventionTranslationMeasure = translationMeasureToDNA3(reader.getTranslationUnit());
    const dna3::RotationMeasure conventionRotationMeasure = rotationMeasureToDNA3(reader.getRotationUnit());

    // The mirror's op lives at its owner LOD (the coarsest LOD where it is
    // active; active nowhere = the chunk that states no LOD).
    const std::uint16_t noLODChunk = numLODs;
    const ChunkLODs opChunks{cfrag, dna3::units::mlOperationIdTable, alloc};
    // A net's LODs, ascending: the mirror's from the per-LOD net list, an
    // ext net's from the listings of the MLP ops naming it (every ext op row
    // reads its own activity).
    auto netActiveLods = impl::makeVec<pma::Vector<n2io::UnitId>>(alloc);
    netActiveLods.resize(numNets);
    if (isLegacyMode) {
        for (std::uint16_t L = 0; L < numLODs; ++L) {
            const auto a = legacy.getNeuralNetworkIndicesForLOD(L);
            for (std::size_t i = 0; i < a.size(); ++i) {
                if (a[i] >= numNets) {
                    continue;
                }
                auto& lods = netActiveLods[a[i]];
                if (lods.empty() || lods.back() != L)
                    lods.push_back(L);
            }
        }
    }
    // Ext: (T, S, O) -> sorted active LODs.
    auto extOpActive = impl::makeVec<pma::Vector<pma::Vector<pma::Vector<n2io::UnitId>>>>(alloc);
    if (!isLegacyMode) {
        const std::uint16_t tc = ext.getMLTypeCount();
        extOpActive.resize(tc);
        for (std::uint16_t T = 0; T < tc; ++T) {
            extOpActive[T].resize(ext.getMLOperationSetCount(T));
            for (std::uint16_t S = 0; S < ext.getMLOperationSetCount(T); ++S)
                extOpActive[T][S].resize(ext.getMLOperationCount(T, S));
        }
        for (std::uint16_t L = 0; L < numLODs; ++L) {
            for (std::uint16_t T = 0; T < tc; ++T) {
                for (std::uint16_t S = 0; S < ext.getMLOperationSetCount(T); ++S) {
                    const auto la = ext.getMLOperationIndicesForLOD(T, S, L);
                    for (std::size_t k = 0; k < la.size(); ++k) {
                        const std::uint16_t O = la[k];
                        if (O < extOpActive[T][S].size()) {
                            auto& lods = extOpActive[T][S][O];
                            if (lods.empty() || lods.back() != L)
                                lods.push_back(L);
                        }
                    }
                }
            }
        }
        for (std::uint16_t T = 0; T < tc; ++T) {
            for (std::uint16_t S = 0; S < ext.getMLOperationSetCount(T); ++S) {
                for (std::uint16_t O = 0; O < ext.getMLOperationCount(T, S); ++O) {
                    if (ext.getMLOperationType(T, S, O) != dna::MachineLearnedBehaviorOperationType::MLP) {
                        continue;
                    }
                    const auto p = ext.getMLOperationParameters(T, S, O);
                    if (p.size() == 0u || p[0] >= numNets) {
                        continue;
                    }
                    auto& lods = netActiveLods[p[0]];
                    for (const auto L : extOpActive[T][S][O]) {
                        const auto at = std::lower_bound(lods.begin(), lods.end(), L);
                        if (at == lods.end() || *at != L) {
                            lods.insert(at, L);
                        }
                    }
                }
            }
        }
    }
    auto ownerOf = [&](const pma::Vector<n2io::UnitId>& activeLods) -> std::uint16_t {
        return activeLods.empty() ? noLODChunk : static_cast<std::uint16_t>(activeLods.back());
    };

    // What one Network op stores of a legacy network: its `numLayers` layers
    // from `firstLayer`, the network's last layer among them cut to its
    // `numRows` rows from `firstRow`, in `chunk`. A network is one op of
    // every layer and row unless it is cut: its last layer is then stored
    // as pieces, one per span of rows stored in one unit, behind the body
    // where layers precede it, which sits in the first piece's chunk. A
    // row is stored in the coarsest listed chunk it or a row behind it is
    // read from - no row index is stored, so a piece is a span of the legacy
    // row order - and the rotation rows one scatter op pairs with one joint
    // in the coarsest of theirs - a transform scatter composes a joint's
    // rotation from the rows of one producer: either rule lifts a row into
    // a coarser chunk than its first reader's. So the pieces run coarsest
    // chunk first in the legacy row order, a row read from two units is
    // stored once, in the coarser reader's piece, which the finer reader
    // names, a row no scatter reads stays between its neighbours, and the
    // rows behind the last one read join its piece.
    struct NetworkSpan {
        std::uint16_t chunk;
        std::uint16_t firstLayer;
        std::uint16_t numLayers;
        std::uint32_t firstRow;
        std::uint32_t numRows;
    };
    // The configuration row of Network op `mlOperationId`: `span` of legacy
    // network `net`.
    struct NetworkRow {
        n2io::PersistentId mlOperationId;
        std::uint16_t net;
        NetworkSpan span;
    };
    // Per chunk, the rows of the Network ops authored there, in authoring
    // order. A Network or scatter op's row is appended once every op is
    // authored, the networks' ahead of the scatters', each finest chunk
    // first - the order their units stand in the store, as an append moves
    // every store byte behind it. A Gather or WeightedSum op's row is
    // appended with its op, from the inputs or weights resolved there.
    auto networkRowsByChunk = impl::makeVec<pma::Vector<NetworkRow>>(alloc);
    networkRowsByChunk.resize(opChunks.length());
    // An op's configuration row is appended to its unit at the op's chunk
    // behind the chunk's rows, as every other insertion here. MLP
    // parameters beyond [netIdx] (per-layer per-LOD row counts) are not
    // stored: the export re-derives them from the consuming scatter ops - a
    // ControlScatter's output controls and their LOD placement, a
    // TransformScatter's rows and its own activity.
    auto appendNetworkRow = [&](n2io::PersistentId opPid, std::uint16_t g, const NetworkSpan& span) -> bool {
        const std::uint32_t L = span.chunk;
        const n2io::LengthType row = cfrag.mlNetworks(L).networks().length();
        if (!fragment.mlNetworks(L).networks().resize(row + 1u)) {
            return passRefused("dnaMLBehaviorToDNA3", "shaping a chunk's ML networks");
        }
        const std::uint16_t networkLayers = legacy.getNeuralNetworkLayerCount(g);
        {
            auto rows = fragment.mlNetworks(L).networks();
            rows[row].mlOperationId() = opPid;
            if (!rows[row].layers().resize(span.numLayers)) {
                return passRefused("dnaMLBehaviorToDNA3", "shaping an ML network's layers");
            }
        }
        for (std::uint16_t stored = 0; stored < span.numLayers; ++stored) {
            const std::uint16_t l = static_cast<std::uint16_t>(span.firstLayer + stored);
            auto layer = fragment.mlNetworks(L).networks()[row].layers()[stored];
            layer.activationFunction() = activationFunctionToDNA3(legacy.getNeuralNetworkLayerActivationFunction(g, l));
            const auto ap = legacy.getNeuralNetworkLayerActivationFunctionParameters(g, l);
            auto apBuf = layer.activationParams();
            if (!apBuf.resize(static_cast<n2io::LengthType>(ap.size()))) {
                return passRefused("dnaMLBehaviorToDNA3", "shaping an ML network layer's activation parameters");
            }
            for (std::size_t k = 0; k < ap.size(); ++k)
                apBuf[static_cast<std::uint32_t>(k)] = ap[k];
            const auto bias = legacy.getNeuralNetworkLayerBiases(g, l);
            const auto wts = legacy.getNeuralNetworkLayerWeights(g, l);
            // Matrix shape: DNA stores one input-weight vector per output
            // unit (biases are per-unit), so out = |biases|, in = |w|/out.
            const std::size_t inputs = bias.size() != 0u ? wts.size() / bias.size() : 0u;
            const bool last = l + 1u == networkLayers;
            const std::size_t first = last ? std::min<std::size_t>(span.firstRow, bias.size()) : 0u;
            const std::size_t rows = last ? std::min<std::size_t>(span.numRows, bias.size() - first) : bias.size();
            // A layer whose weights are not one vector per output unit keeps
            // them whole: only a whole layer reaches here with such a shape.
            const std::size_t weightsFirst = rows == bias.size() ? 0u : first * inputs;
            const std::size_t weightsLength = rows == bias.size() ? wts.size() : rows * inputs;
            auto biasBuf = layer.biases();
            if (!biasBuf.resize(static_cast<n2io::LengthType>(rows))) {
                return passRefused("dnaMLBehaviorToDNA3", "shaping an ML network layer's biases");
            }
            for (std::size_t k = 0; k < rows; ++k)
                biasBuf[static_cast<std::uint32_t>(k)] = bias[first + k];
            auto wtsBuf = layer.weights();
            if (!wtsBuf.resize(static_cast<n2io::LengthType>(weightsLength))) {
                return passRefused("dnaMLBehaviorToDNA3", "shaping an ML network layer's weights");
            }
            for (std::size_t k = 0; k < weightsLength; ++k)
                wtsBuf[static_cast<std::uint32_t>(k)] = wts[weightsFirst + k];
            layer.numOutputs() = static_cast<std::uint32_t>(rows);
            layer.numInputs() = static_cast<std::uint32_t>(inputs);
        }
        return true;
    };
    auto appendGatherRow = [&](std::uint32_t L, n2io::PersistentId opPid, const pma::Vector<n2io::PersistentId>& inputs) -> bool {
        const n2io::LengthType row = cfrag.mlGathers(L).gathers().length();
        if (!fragment.mlGathers(L).gathers().resize(row + 1u)) {
            return passRefused("dnaMLBehaviorToDNA3", "shaping a chunk's ML gathers");
        }
        auto rows = fragment.mlGathers(L).gathers();
        rows[row].mlOperationId() = opPid;
        auto list = rows[row].inputControlIds();
        if (!list.resize(static_cast<n2io::LengthType>(inputs.size()))) {
            return passRefused("dnaMLBehaviorToDNA3", "shaping an ML gather's inputs");
        }
        for (std::size_t k = 0; k < inputs.size(); ++k) {
            list[static_cast<std::uint32_t>(k)] = inputs[k];
        }
        return true;
    };
    auto appendWeightedSumRow = [&](std::uint32_t L, n2io::PersistentId opPid, const pma::Vector<float>& weights) -> bool {
        const n2io::LengthType row = cfrag.mlWeightedSums(L).weightedSums().length();
        if (!fragment.mlWeightedSums(L).weightedSums().resize(row + 1u)) {
            return passRefused("dnaMLBehaviorToDNA3", "shaping a chunk's ML weighted sums");
        }
        auto rows = fragment.mlWeightedSums(L).weightedSums();
        rows[row].mlOperationId() = opPid;
        auto list = rows[row].weights();
        if (!list.resize(static_cast<n2io::LengthType>(weights.size()))) {
            return passRefused("dnaMLBehaviorToDNA3", "shaping an ML weighted sum's weights");
        }
        for (std::size_t k = 0; k < weights.size(); ++k) {
            list[static_cast<std::uint32_t>(k)] = weights[k];
        }
        return true;
    };
    auto appendControlScatterRow = [&](std::uint32_t L,
                                       n2io::PersistentId opPid,
                                       const pma::Vector<n2io::PersistentId>& controls,
                                       const pma::Vector<std::uint32_t>& sources) -> bool {
        const n2io::LengthType row = cfrag.mlControlScatters(L).controlScatters().length();
        if (!fragment.mlControlScatters(L).controlScatters().resize(row + 1u)) {
            return passRefused("dnaMLBehaviorToDNA3", "shaping a chunk's ML control scatters");
        }
        const auto length = static_cast<n2io::LengthType>(controls.size());
        {
            auto rows = fragment.mlControlScatters(L).controlScatters();
            rows[row].mlOperationId() = opPid;
            if (!rows[row].outputMLControlIds().resize(length)) {
                return passRefused("dnaMLBehaviorToDNA3", "shaping an ML control scatter's outputs");
            }
        }
        auto entry = fragment.mlControlScatters(L).controlScatters()[row];
        auto controlRow = entry.outputMLControlIds();
        auto defaultRow = entry.defaultValues();
        auto sourceRow = entry.sourceIndices();
        for (std::uint32_t i = 0; i < length; ++i) {
            controlRow[i] = controls[i];
            defaultRow[i] = kRestoredScatterDefaultValue;
            sourceRow[i] = sources[i];
        }
        return true;
    };
    auto appendTransformScatterRow = [&](std::uint32_t L,
                                         n2io::PersistentId opPid,
                                         const pma::Vector<n2io::PersistentId>& joints,
                                         const pma::Vector<dna3::JointAttribute>& attributes,
                                         const pma::Vector<std::uint32_t>& sources) -> bool {
        const n2io::LengthType row = cfrag.mlTransformScatters(L).transformScatters().length();
        if (!fragment.mlTransformScatters(L).transformScatters().resize(row + 1u)) {
            return passRefused("dnaMLBehaviorToDNA3", "shaping a chunk's ML transform scatters");
        }
        const auto length = static_cast<n2io::LengthType>(joints.size());
        {
            auto rows = fragment.mlTransformScatters(L).transformScatters();
            rows[row].mlOperationId() = opPid;
            rows[row].coordinateSystem() = conventionCoords;
            rows[row].rotationSequence() = conventionSequence;
            rows[row].rotationSigns() = conventionSigns;
            rows[row].translationMeasure() = conventionTranslationMeasure;
            rows[row].rotationMeasure() = conventionRotationMeasure;
            if (!rows[row].outputJointIds().resize(length)) {
                return passRefused("dnaMLBehaviorToDNA3", "shaping an ML transform scatter's outputs");
            }
        }
        auto entry = fragment.mlTransformScatters(L).transformScatters()[row];
        auto jointRow = entry.outputJointIds();
        auto attrRow = entry.outputAttributes();
        auto sourceRow = entry.sourceIndices();
        for (std::uint32_t i = 0; i < length; ++i) {
            jointRow[i] = joints[i];
            attrRow[i] = attributes[i];
            sourceRow[i] = sources[i];
        }
        return true;
    };

    // Runtime-buffer index [raw | psd | ml | rbf] -> control PID; null for a
    // position outside the buffer, so an ext parameter (uint32) is judged
    // whole and never narrowed onto the control its low half names.
    auto resolveControlPid = [&](std::uint32_t rtIdx) -> n2io::PersistentId {
        if (rtIdx < numRawControls) {
            if (rtIdx < rawGather.size())
                return rawGather[rtIdx];
        } else if (rtIdx < mlRangeStart) {
            const std::uint16_t s = static_cast<std::uint16_t>(rtIdx - numRawControls);
            if (s < psdGather.size())
                return psdGather[s];
        } else if (rtIdx < mlRangeEnd) {
            const std::uint16_t s = static_cast<std::uint16_t>(rtIdx - mlRangeStart);
            if (s < mlGather.size())
                return mlGather[s];
        } else if (rtIdx < rbfRangeEnd) {
            const std::uint16_t s = static_cast<std::uint16_t>(rtIdx - mlRangeEnd);
            if (s < rbfGather.size())
                return rbfGather[s];
        }
        return n2io::PersistentId{};
    };
    auto isFusedRt = [&](std::uint16_t rtIdx) -> bool {
        return rtIdx >= mlRangeStart && rtIdx < mlRangeEnd && static_cast<std::size_t>(rtIdx - mlRangeStart) < mlGather.size() &&
               mlGather[static_cast<std::size_t>(rtIdx - mlRangeStart)] == n2io::PersistentId{};
    };
    const auto controlActivityOf = controlActivityOver(cfrag, numLODs, alloc);

    // The reverse recovers (m, r) from the ordinal-sorted union of chunks
    // via the meshIds column.
    auto regionIndexByMeshRegion = impl::makeHashed<impl::KeyIndexMap>(alloc);
    auto regionPids = impl::makeVec<n2io::PersistentId>(alloc);
    // Per region, the chunk of the LOD the formats list its mesh at, the
    // chunk that states no LOD for none.
    auto regionMeshUnits = impl::makeVec<std::uint16_t>(alloc);
    {
        // DNA mesh m -> pid via the DNA list recorded at assignment (a merged-in
        // RDF twin never captures it).
        const auto dnaMeshOrder = meshOrderOf(cfrag, Format::DNA, alloc);
        const auto chunkOfMesh = objectChunks(cfrag, dna3::objects::Mesh, alloc);
        // Assign in (mesh, region) order: region ordinal rank preserves the
        // (m, r) sequence across chunks, which is how the reverse recovers r.
        for (std::uint16_t m = 0; m < numMeshes; ++m) {
            const std::uint16_t numRegions = legacy.getMeshRegionCount(m);
            n2io::PersistentId meshPid{};
            if (m < dnaMeshOrder.size())
                meshPid = dnaMeshOrder[m];
            const auto chunkIt = chunkOfMesh.find(meshPid);
            if (numRegions != 0u && chunkIt == chunkOfMesh.end()) {
                return passRefused("dnaMLBehaviorToDNA3", "finding the unit of a mesh region's mesh");
            }
            for (std::uint16_t r = 0; r < numRegions; ++r) {
                // A region is stored in its mesh's unit.
                const n2io::UnitId chunk = chunkIt->second;
                const auto meshListing = storedMeshListing(cfrag, chunk, numLODs, meshPid, alloc);
                regionMeshUnits.push_back(meshListing.empty() ? noLODChunk : static_cast<std::uint16_t>(meshListing.back()));
                std::uint32_t slot = 0;
                {
                    auto mrView = fragment.meshRegions(chunk);
                    auto ids = mrView.ids();
                    slot = static_cast<std::uint32_t>(ids.length());
                    if (!ids.resize(slot + 1u)) {
                        return passRefused("dnaMLBehaviorToDNA3", "assigning a mesh region's id");
                    }
                    if (!mrView.names().resize(slot + 1u)) {
                        return passRefused("dnaMLBehaviorToDNA3", "authoring a mesh region's name");
                    }
                    if (!mrView.meshIds().resize(slot + 1u)) {
                        return passRefused("dnaMLBehaviorToDNA3", "shaping the mesh region meshes");
                    }
                }
                {
                    const auto nm = legacy.getMeshRegionName(m, r);
                    auto names = fragment.meshRegions(chunk).names();
                    if (!writeStringToBuffer(names[slot], nm.data(), nm.size())) {
                        return passRefused("dnaMLBehaviorToDNA3", "authoring a mesh region's name");
                    }
                }
                {
                    auto meshIdsCol = fragment.meshRegions(chunk).meshIds();
                    meshIdsCol[slot] = meshPid;
                }
                const std::uint32_t key = (static_cast<std::uint32_t>(m) << 16) | r;
                const std::uint32_t index = static_cast<std::uint32_t>(regionPids.size());
                regionIndexByMeshRegion.emplace(key, index);
                regionPids.push_back(fragment.meshRegions(chunk).ids()[slot]);
            }
        }
    }

    // ML joints pairings per runtime-buffer index: (joint, attribute, the
    // joint's legacy activity). A pairing whose output names no joint in
    // range is skipped; one whose input no scatter writes has no
    // TransformScatter output to become and is dropped under one Loss entry
    // over every such pairing. A joint attribute more than one of the others
    // write drops none of them: one Contradiction entry counts the pairings
    // past each attribute's first and names the first of them - the legacy
    // evaluator adds the writers of a translation or a scale and reads a
    // joint's rotation from the joint's first rotation pairing alone - and
    // validation reports their rows as MLScatterOutputDuplicate.
    struct Pairing {
        std::uint16_t jointGlobal;
        n2io::PersistentId joint;
        dna3::JointAttribute attribute;
        const pma::Vector<n2io::UnitId>* jointActive;
    };
    // A joint is resident where the legacy lists it or lists a descendant:
    // the driver pass lists a parent at every LOD its children are.
    // `jointListed` marks the joints the legacy lists itself.
    auto jointActiveByGlobal = impl::makeVec<pma::Vector<n2io::UnitId>>(alloc);
    jointActiveByGlobal.resize(def.getJointCount());
    pma::Vector<std::uint8_t> jointListed(def.getJointCount(), std::uint8_t{0}, alloc);
    for (std::uint16_t L = 0; L < numLODs; ++L) {
        const auto idx = def.getJointIndicesForLOD(L);
        for (std::size_t i = 0; i < idx.size(); ++i) {
            std::uint16_t joint = idx[i];
            if (joint < jointListed.size()) {
                jointListed[joint] = 1u;
            }
            while (joint < jointActiveByGlobal.size()) {
                auto& lods = jointActiveByGlobal[joint];
                if (!lods.empty() && lods.back() == L) {
                    break;
                }
                lods.push_back(L);
                const std::uint16_t parent = def.getJointParentIndex(joint);
                if (parent == joint) {
                    break;
                }
                joint = parent;
            }
        }
    }
    // Pairings in pairing order; `pairingListOf` names, per runtime-buffer
    // index, its list of pairing indices.
    auto pairings = impl::makeVec<Pairing>(alloc);
    auto pairingLists = impl::makeVec<pma::Vector<std::uint32_t>>(alloc);
    auto pairingListOf = impl::makeHashed<impl::KeyIndexMap>(alloc);
    {
        impl::DroppedIndices unwrittenPairings;
        // The gate passes an output past the rig's joints: it has no row.
        impl::DroppedIndices pastJointPairings;
        auto writerOf = impl::makeHashed<impl::KeyIndexMap>(alloc);  // output -> first input
        std::size_t rewritten = 0;
        std::uint16_t firstRewrittenOut = 0;
        std::uint16_t firstWriters[2] = {0u, 0u};
        const std::size_t numEntries = std::min(mljInputIndices.size(), mljOutputIndices.size());
        for (std::size_t i = 0; i < numEntries; ++i) {
            const std::uint16_t ctrlIdx = mljInputIndices[i];
            const std::uint16_t outIdx = mljOutputIndices[i];
            const std::uint16_t jointGlobalIdx = static_cast<std::uint16_t>(outIdx / numAttrs);
            const std::uint16_t attrSlot = static_cast<std::uint16_t>(outIdx % numAttrs);
            if (jointGlobalIdx >= resolvedJoints.size()) {
                pastJointPairings.add(i);
                continue;
            }
            if (ctrlIdx >= roles.scatterWrittenRt.size() || roles.scatterWrittenRt[ctrlIdx] == 0u) {
                unwrittenPairings.add(i);
                continue;
            }
            const auto writer = writerOf.emplace(outIdx, ctrlIdx);
            if (!writer.second) {
                if (rewritten == 0u) {
                    firstRewrittenOut = outIdx;
                    firstWriters[0] = static_cast<std::uint16_t>(writer.first->second);
                    firstWriters[1] = ctrlIdx;
                }
                ++rewritten;
            }
            auto it = pairingListOf.find(ctrlIdx);
            if (it == pairingListOf.end()) {
                const std::uint32_t index = static_cast<std::uint32_t>(pairingLists.size());
                it = pairingListOf.emplace(ctrlIdx, index).first;
                pairingLists.emplace_back();
            }
            pairingLists[it->second].push_back(static_cast<std::uint32_t>(pairings.size()));
            pairings.push_back(Pairing{jointGlobalIdx,
                                       resolvedJoints[jointGlobalIdx],
                                       jointAttributeFromModular(attrSlot, mljRotType),
                                       &jointActiveByGlobal[jointGlobalIdx]});
        }
        if (pastJointPairings.numIndices != 0u) {
            char note[224];
            std::snprintf(note,
                          sizeof(note),
                          "mlJoints: %zu pairing(s) %zu..%zu name a joint past the rig's %zu joints; dropped",
                          pastJointPairings.numIndices,
                          pastJointPairings.first,
                          pastJointPairings.last,
                          resolvedJoints.size());
            addNote(report, Report::Code::MLJointsPairingsPastJoints, note);
        }
        if (unwrittenPairings.numIndices != 0u) {
            char note[224];
            std::snprintf(note,
                          sizeof(note),
                          "mlJoints: %zu pairing(s) %zu..%zu name an input no scatter writes; dropped (a TransformScatter "
                          "output carries a network output only)",
                          unwrittenPairings.numIndices,
                          unwrittenPairings.first,
                          unwrittenPairings.last);
            addNote(report, Report::Code::MLJointsPairingsNameUnwrittenInput, note);
        }
        if (rewritten != 0u) {
            char note[256];
            std::snprintf(note,
                          sizeof(note),
                          "mlJoints: malformed DNA - %zu ML joints pairing(s) write a joint attribute an earlier pairing "
                          "writes: joint %u %s is written from runtime inputs %u and %u; none dropped for it - "
                          "dna3algo::validate's MLScatterOutputDuplicate",
                          rewritten,
                          static_cast<unsigned>(firstRewrittenOut / numAttrs),
                          legacyAttributeTag(
                              jointAttributeFromModular(static_cast<std::uint16_t>(firstRewrittenOut % numAttrs), mljRotType)),
                          static_cast<unsigned>(firstWriters[0]),
                          static_cast<unsigned>(firstWriters[1]));
            addNote(report, Report::Code::MLJointsPairingsWriteOneAttribute, note);
        }
        // A type key the module omits is read as the evaluator reads an absent
        // one, and the export writes that reading as the key: with entries
        // laid out by it, the reading is the import's choice, named here.
        if (!pairings.empty()) {
            struct TypeKey {
                dna::MachineLearnedBehaviorParameterKey key;
                const char* name;
                const char* reading;
            };
            const TypeKey typeKeys[] = {
                {dna::MachineLearnedBehaviorParameterKey::JointTranslationType, "JointTranslationType", "Vector"},
                {dna::MachineLearnedBehaviorParameterKey::JointRotationType, "JointRotationType", "EulerAngles"},
                {dna::MachineLearnedBehaviorParameterKey::JointScaleType, "JointScaleType", "Vector"}};
            auto absent = impl::makeString(alloc);
            for (const auto& typeKey : typeKeys) {
                if (lookupOpt(typeKey.key) >= 0) {
                    continue;
                }
                absent += absent.empty() ? "" : ", ";
                absent += typeKey.name;
                absent += " (read as ";
                absent += typeKey.reading;
                absent += ")";
            }
            if (!absent.empty()) {
                char head[128];
                const int headLength =
                    std::snprintf(head,
                                  sizeof(head),
                                  "mlJoints: the import keeps %zu paired entries, laid out at %u attributes per joint, without "
                                  "the type key(s) ",
                                  pairings.size(),
                                  static_cast<unsigned>(numAttrs));
                auto note = impl::makeString(head, static_cast<std::size_t>(headLength), alloc);
                note += absent;
                note += ", the evaluator's reading of an absent key";
                addNote(report, Report::Code::MLJointsTypeKeysAbsent, note.c_str());
            }
        }
        if (!pairings.empty() && !conventionComplete) {
            const char* const names[] = {"JointCoordinateSystemAxisX",
                                         "JointCoordinateSystemAxisY",
                                         "JointCoordinateSystemAxisZ",
                                         "JointRotationSignAxisX",
                                         "JointRotationSignAxisY",
                                         "JointRotationSignAxisZ",
                                         "JointRotationSequence"};
            const std::int32_t values[] = {mljCoordX, mljCoordY, mljCoordZ, mljRotSignX, mljRotSignY, mljRotSignZ, mljRotSeq};
            auto note = impl::makeString(alloc);
            note += "mlJoints: the ML joint module omits convention keys (";
            const char* separator = "";
            for (std::size_t i = 0; i < 7u; ++i) {
                if (values[i] < 0) {
                    note += separator;
                    note += names[i];
                    separator = ", ";
                }
            }
            note += "); the legacy evaluator reads such a module in the rig's own convention, which every "
                    "TransformScatter op takes";
            addNote(report, Report::Code::MLJointsConventionKeysAbsent, note.c_str());
        }
    }

    // One legacy scatter becomes ops over its work buffer, one per chunk
    // and piece of its network: a row lives in the unit of the coarsest LOD
    // where the legacy op runs, computes its position and the output can
    // land - a paired output's joint is resident there, a control is active
    // there - the chunk that states no LOD when there is none, and its op is active at
    // the LODs the legacy op runs at up to that chunk. A row names its
    // output position in `sourceIndices`; a paired output's row is a
    // TransformScatter row, an
    // output whose control still exists a ControlScatter (twin) row; an
    // output paired more than once, or two outputs pairing one (joint,
    // attribute), take one op per row within the chunk. `ops[0]` represents
    // the group at the legacy op's position.
    // The export derives the legacy row prefix from the placement, so rows
    // per LOD the placement does not reproduce are one Loss entry.
    // The configuration row an op takes once assigned: joints, attributes and
    // positions for a TransformScatter op, controls and positions for a twin.
    // The op is stored in `chunk` and reads op `producerOp` of those its
    // producer is stored as.
    struct GroupOp {
        dna3::MLOperationType type;
        pma::Vector<n2io::UnitId> active;
        pma::Vector<n2io::PersistentId> outputs;
        pma::Vector<dna3::JointAttribute> attributes;
        pma::Vector<std::uint32_t> sources;
        std::uint16_t chunk;
        std::uint32_t producerOp;
    };
    struct ScatterGroup {
        pma::Vector<GroupOp> ops;
    };
    auto groups = impl::makeVec<ScatterGroup>(alloc);
    std::size_t dualOutputs = 0;
    // Per joint the legacy lists at no LOD, the rows placed on it through a
    // listed descendant (a never-resident joint's rows reach the chunk that
    // states no LOD and are not counted): a network driving a joint the legacy never
    // lists is a defect of the legacy data - only the missing listing kept
    // the legacy evaluator from forwarding the values - so the rows stay,
    // under one Repair entry per such joint.
    pma::Vector<std::uint32_t> unlistedRows(def.getJointCount(), std::uint32_t{0}, alloc);
    // A legacy scatter's output k is position `offset + k` of its MLP's
    // output vector; `operator()(L)` is one past the last of its `outputs`
    // positions the MLP's row prefix computes at a LOD the op is listed
    // active at. The mirror has no row metadata (its MLP ops carry no row
    // counts and its export lists the scatter where the net is), so it
    // carries no reader and computes every output.
    struct LegacyRows {
        const dna::Reader* extReader;
        std::uint16_t T;
        std::uint16_t S;
        std::uint16_t O;
        std::uint32_t offset;
        std::size_t outputs;

        std::size_t operator()(std::uint16_t L) const {
            return offset + (extReader != nullptr ? scatterOutputsAtLod(*extReader, T, S, O, L, outputs) : outputs);
        }
    };
    // The export gives fused outputs their recorded slots back in scatter
    // and output order, so the legacy slots must come in that order; the
    // first fused output out of sequence is one Loss entry (the outputs
    // swap controls on export).
    struct FusedSlotOrder {
        std::uint16_t lastSlot;
        bool any;
        bool reported;
    };
    FusedSlotOrder fusedSlotOrder{0u, false, false};
    auto buildScatterGroup = [&](av::ConstArrayView<std::uint16_t> outputs,
                                 const pma::Vector<n2io::UnitId>& opActive,
                                 const LegacyRows& legacyRows,
                                 const char* nameBase,
                                 ScatterGroup& group) {
        const std::uint32_t offset = legacyRows.offset;
        // One past the last position of the op's span the legacy computes
        // per LOD; nothing where it is not listed.
        const std::size_t spanEnd = static_cast<std::size_t>(offset) + outputs.size();
        pma::Vector<std::size_t> rowsAt(numLODs, std::size_t{0}, alloc);
        for (const auto L : opActive) {
            rowsAt[L] = std::min(legacyRows(static_cast<std::uint16_t>(L)), spanEnd);
        }
        // The listed LODs at or below `chunk`, ascending; none for the chunk that states no LOD.
        auto activeUpTo = [&](std::uint16_t chunk) -> pma::Vector<n2io::UnitId> {
            auto active = impl::makeVec<n2io::UnitId>(alloc);
            for (const auto A : opActive) {
                if (chunk != noLODChunk && A <= chunk) {
                    active.push_back(A);
                }
            }
            return active;
        };
        // The coarsest LOD the op computes position `position` at where
        // `lands` holds (null: everywhere), the chunk that states no LOD when none.
        auto chunkOf = [&](std::uint32_t position, const pma::Vector<n2io::UnitId>* lands) -> std::uint16_t {
            std::uint16_t chunk = noLODChunk;
            for (const auto L : opActive) {
                if (position < rowsAt[L] && (lands == nullptr || std::binary_search(lands->begin(), lands->end(), L))) {
                    chunk = static_cast<std::uint16_t>(L);
                }
            }
            return chunk;
        };
        struct Row {
            std::uint32_t position;
            n2io::PersistentId joint;
            dna3::JointAttribute attribute;
            std::uint16_t chunk;
        };
        auto rows = impl::makeVec<Row>(alloc);
        struct TwinRow {
            std::uint32_t position;
            n2io::PersistentId control;
            std::uint16_t chunk;
        };
        auto twinRows = impl::makeVec<TwinRow>(alloc);
        // A position outside the runtime buffer names no control: the twin
        // lists no row for it.
        impl::DroppedIndices unresolvedOutputs;
        // The subject of the group's Loss entries, formatted once one is due.
        const auto scatterSubject = [nameBase](char (&subject)[96]) {
            std::snprintf(subject, sizeof(subject), "ML scatter %s", nameBase);
        };
        for (std::uint32_t k = 0; k < outputs.size(); ++k) {
            const std::uint16_t rt = outputs[k];
            const std::uint32_t position = offset + k;
            const bool fused = isFusedRt(rt);
            if (!fused) {
                const auto control = resolveControlPid(rt);
                if (control == n2io::PersistentId{}) {
                    unresolvedOutputs.add(k);
                } else {
                    twinRows.push_back(TwinRow{position, control, chunkOf(position, controlActivityOf.find(control))});
                }
            }
            const auto pit = pairingListOf.find(rt);
            if (pit == pairingListOf.end()) {
                continue;
            }
            if (!fused && rt >= mlRangeStart && rt < mlRangeEnd) {
                ++dualOutputs;
            }
            if (fused) {
                const std::uint16_t slot = static_cast<std::uint16_t>(rt - mlRangeStart);
                if (fusedSlotOrder.any && slot <= fusedSlotOrder.lastSlot && !fusedSlotOrder.reported) {
                    fusedSlotOrder.reported = true;
                    char subject[96];
                    scatterSubject(subject);
                    char note[384];
                    std::snprintf(note,
                                  sizeof(note),
                                  "%s: fused ML controls are not in scatter and output order (output %u is control %.*s, "
                                  "slot %u after slot %u); the export gives the recorded slots back in that order, so these "
                                  "outputs swap controls",
                                  subject,
                                  static_cast<unsigned>(k),
                                  static_cast<int>(std::min<std::size_t>(legacy.getMLControlName(slot).size(), 128u)),
                                  legacy.getMLControlName(slot).data(),
                                  static_cast<unsigned>(slot),
                                  static_cast<unsigned>(fusedSlotOrder.lastSlot));
                    addNote(report, Report::Code::MLControlsOutOfScatterOrder, note);
                }
                fusedSlotOrder.lastSlot = slot;
                fusedSlotOrder.any = true;
            }
            for (const auto p : pairingLists[pit->second]) {
                const auto& pairing = pairings[p];
                const std::uint16_t chunk = chunkOf(position, pairing.jointActive);
                if (chunk != noLODChunk && jointListed[pairing.jointGlobal] == 0u) {
                    ++unlistedRows[pairing.jointGlobal];
                }
                rows.push_back(Row{position, pairing.joint, pairing.attribute, chunk});
            }
        }
        // Authoring order of the group's ops: the coarsest chunk first, the
        // chunk that states no LOD last.
        auto coarsestFirst = [&](std::uint16_t ca, std::uint16_t cb) -> bool {
            if ((ca == noLODChunk) != (cb == noLODChunk)) {
                return cb == noLODChunk;
            }
            return ca > cb;
        };
        // A row goes to the first op of its chunk that does not yet read its
        // position or name its (joint, attribute); rows are created in
        // position order, so an op's rows are too.
        struct TransformOp {
            std::uint16_t chunk;
            pma::Vector<std::uint32_t> rowIndices;
            pma::Vector<std::uint8_t> taken;  // by position
        };
        auto namesSameOutput = [&](const TransformOp& op, const Row& row) -> bool {
            for (const auto r : op.rowIndices) {
                if (rows[r].joint.ordinal() == row.joint.ordinal() && rows[r].attribute == row.attribute) {
                    return true;
                }
            }
            return false;
        };
        auto transformOps = impl::makeVec<TransformOp>(alloc);
        for (std::size_t r = 0; r < rows.size(); ++r) {
            std::size_t target = transformOps.size();
            for (std::size_t o = 0; o < transformOps.size(); ++o) {
                const auto& candidate = transformOps[o];
                if (candidate.chunk != rows[r].chunk) {
                    continue;
                }
                if (rows[r].position < candidate.taken.size() && candidate.taken[rows[r].position] != 0u) {
                    continue;
                }
                if (namesSameOutput(candidate, rows[r])) {
                    continue;
                }
                target = o;
                break;
            }
            if (target == transformOps.size()) {
                TransformOp op{rows[r].chunk, pma::Vector<std::uint32_t>{alloc}, pma::Vector<std::uint8_t>{alloc}};
                transformOps.push_back(std::move(op));
            }
            auto& op = transformOps[target];
            if (op.taken.size() <= rows[r].position) {
                op.taken.resize(static_cast<std::size_t>(rows[r].position) + 1u, std::uint8_t{0});
            }
            op.taken[rows[r].position] = 1u;
            op.rowIndices.push_back(static_cast<std::uint32_t>(r));
        }
        auto opOrder = impl::makeVec<std::uint32_t>(alloc);
        for (std::size_t o = 0; o < transformOps.size(); ++o) {
            opOrder.push_back(static_cast<std::uint32_t>(o));
        }
        std::stable_sort(opOrder.begin(), opOrder.end(), [&](std::uint32_t a, std::uint32_t b) {
            return coarsestFirst(transformOps[a].chunk, transformOps[b].chunk);
        });
        for (std::size_t rank = 0; rank < opOrder.size(); ++rank) {
            const auto& op = transformOps[opOrder[rank]];
            GroupOp authored{dna3::MLOperationType::TransformScatter,
                             activeUpTo(op.chunk),
                             pma::Vector<n2io::PersistentId>{alloc},
                             pma::Vector<dna3::JointAttribute>{alloc},
                             pma::Vector<std::uint32_t>{alloc},
                             op.chunk,
                             0u};
            for (const auto r : op.rowIndices) {
                authored.outputs.push_back(rows[r].joint);
                authored.attributes.push_back(rows[r].attribute);
                authored.sources.push_back(rows[r].position);
            }
            group.ops.push_back(std::move(authored));
        }
        // One twin per chunk a twin row names, its rows in position order. A
        // scatter pairing no output keeps one twin, active wherever the
        // legacy op is listed: the export folds a group only through a
        // paired output, so its row prefix is its controls' activity alone.
        // A row no listed LOD computes stays on the chunk that states no LOD:
        // its control's one consumer is then a row of that chunk, so the
        // control's owner stays there too and the export derives no row.
        if (rows.empty()) {
            for (auto& row : twinRows) {
                if (row.chunk != noLODChunk) {
                    row.chunk = opActive.empty() ? noLODChunk : static_cast<std::uint16_t>(opActive.back());
                }
            }
        }
        auto twinChunks = impl::makeVec<std::uint16_t>(alloc);
        for (const auto& row : twinRows) {
            if (std::find(twinChunks.begin(), twinChunks.end(), row.chunk) == twinChunks.end()) {
                twinChunks.push_back(row.chunk);
            }
        }
        std::sort(twinChunks.begin(), twinChunks.end(), coarsestFirst);
        for (const auto chunk : twinChunks) {
            GroupOp twin{dna3::MLOperationType::ControlScatter,
                         activeUpTo(chunk),
                         pma::Vector<n2io::PersistentId>{alloc},
                         pma::Vector<dna3::JointAttribute>{alloc},
                         pma::Vector<std::uint32_t>{alloc},
                         chunk,
                         0u};
            for (const auto& row : twinRows) {
                if (row.chunk == chunk) {
                    twin.outputs.push_back(row.control);
                    twin.sources.push_back(row.position);
                }
            }
            group.ops.push_back(std::move(twin));
        }
        pma::Vector<std::uint8_t> reached(numLODs, std::uint8_t{0}, alloc);
        for (const auto& op : group.ops) {
            for (const auto L : op.active) {
                reached[L] = 1u;
            }
        }
        bool listedEverywhereReached = !group.ops.empty();
        for (const auto L : opActive) {
            listedEverywhereReached = listedEverywhereReached && reached[L] != 0u;
        }
        // The mirror's scatter has no listing of its own, so an op without
        // rows carries the listed LODs no row reaches and the export reads
        // the mirror back through it. An ext scatter is listed where an
        // output of it is used: a listed LOD no row reaches is malformed
        // and repaired, and a scatter left without a row is one op of the
        // chunk that states no LOD, listed nowhere.
        if (legacyRows.extReader == nullptr) {
            if (!listedEverywhereReached) {
                group.ops.push_back(GroupOp{dna3::MLOperationType::ControlScatter,
                                            opActive,
                                            pma::Vector<n2io::PersistentId>{alloc},
                                            pma::Vector<dna3::JointAttribute>{alloc},
                                            pma::Vector<std::uint32_t>{alloc},
                                            ownerOf(opActive),
                                            0u});
            }
        } else {
            auto unused = impl::makeVec<n2io::UnitId>(alloc);
            auto repaired = impl::makeVec<n2io::UnitId>(alloc);
            for (const auto L : opActive) {
                (reached[L] != 0u ? repaired : unused).push_back(L);
            }
            if (!unused.empty()) {
                char before[64];
                char unusedText[64];
                char after[64];
                impl::listingText(opActive, before);
                impl::listingText(unused, unusedText);
                impl::listingText(repaired, after);
                char note[384];
                std::snprintf(note,
                              sizeof(note),
                              "ML scatter %s: malformed DNA - listed at LODs [%s] while none of its outputs is used at LODs "
                              "[%s]; the scatter is stored where its outputs are used and listed at LODs [%s]",
                              nameBase,
                              before,
                              unusedText,
                              after);
                addNote(report, Report::Code::MLOperationListedWhereUnused, note);
            }
            if (group.ops.empty()) {
                group.ops.push_back(GroupOp{dna3::MLOperationType::ControlScatter,
                                            pma::Vector<n2io::UnitId>{alloc},
                                            pma::Vector<n2io::PersistentId>{alloc},
                                            pma::Vector<dna3::JointAttribute>{alloc},
                                            pma::Vector<std::uint32_t>{alloc},
                                            noLODChunk,
                                            0u});
            }
        }
        // An ext op's legacy rows against the ones the export derives from
        // this placement, both counted from the op's offset: at a LOD, one
        // past the last position of a row whose op is active there and,
        // for a twin row, whose control is active there. A LOD the listing
        // repair removes states no row: its entry covers it.
        if (legacyRows.extReader != nullptr) {
            auto legacyList = impl::makeVec<char>(alloc);
            auto derivedList = impl::makeVec<char>(alloc);
            auto appendCell = [](pma::Vector<char>& list, std::size_t rowsThere) {
                char cell[32];
                const auto n = static_cast<std::size_t>(
                    std::snprintf(cell, sizeof(cell), "%s%u", list.empty() ? "" : " ", static_cast<unsigned>(rowsThere)));
                list.insert(list.end(), cell, cell + n);
            };
            bool disagree = false;
            for (std::uint16_t L = 0; L < numLODs; ++L) {
                const bool listed = reached[L] != 0u && std::find(opActive.begin(), opActive.end(), L) != opActive.end();
                std::size_t derivedAt = 0;
                for (const auto& row : rows) {
                    if (listed && row.chunk != noLODChunk && L <= row.chunk) {
                        derivedAt = std::max(derivedAt, static_cast<std::size_t>(row.position) + 1u - offset);
                    }
                }
                for (const auto& row : twinRows) {
                    if (!listed || row.chunk == noLODChunk || L > row.chunk) {
                        continue;
                    }
                    const auto* controlLods = controlActivityOf.find(row.control);
                    if (controlLods != nullptr && std::binary_search(controlLods->begin(), controlLods->end(), L)) {
                        derivedAt = std::max(derivedAt, static_cast<std::size_t>(row.position) + 1u - offset);
                    }
                }
                const std::size_t legacyAt = listed && rowsAt[L] > offset ? rowsAt[L] - offset : 0u;
                disagree = disagree || legacyAt != derivedAt;
                appendCell(legacyList, legacyAt);
                appendCell(derivedList, derivedAt);
            }
            if (disagree) {
                char subject[96];
                scatterSubject(subject);
                const char* const format =
                    "%s: legacy and derived rows per LOD differ (an output whose joint is resident nowhere the op computes "
                    "it, one naming no control, a control referenced past the prefix, or a prefix growing with the LOD): "
                    "legacy [%.*s], derived [%.*s]; the stated rows dropped, the export derives them from the placement";
                const int length = std::snprintf(nullptr,
                                                 0,
                                                 format,
                                                 subject,
                                                 static_cast<int>(legacyList.size()),
                                                 legacyList.data(),
                                                 static_cast<int>(derivedList.size()),
                                                 derivedList.data());
                auto note = impl::makeVec<char>(alloc);
                note.resize(static_cast<std::size_t>(length < 0 ? 0 : length) + 1u, '\0');
                std::snprintf(note.data(),
                              note.size(),
                              format,
                              subject,
                              static_cast<int>(legacyList.size()),
                              legacyList.data(),
                              static_cast<int>(derivedList.size()),
                              derivedList.data());
                addNote(report, Report::Code::MLScatterRowsPerLODStatedOtherwise, note.data());
            }
        }
        if (unresolvedOutputs.numIndices != 0u) {
            char subject[96];
            scatterSubject(subject);
            impl::reportUnresolvedMembers(report, subject, "outputs", unresolvedOutputs, "");
        }
    };

    // The regions each net is listed under, in (mesh, region) order.
    struct NetRegion {
        std::uint32_t index;
        std::uint16_t mesh;
        std::uint16_t region;
    };
    auto regionsByGlobalNet = impl::makeVec<pma::Vector<NetRegion>>(alloc);
    regionsByGlobalNet.resize(numNets);
    for (std::uint16_t m = 0; m < numMeshes; ++m) {
        const std::uint16_t numRegions = legacy.getMeshRegionCount(m);
        for (std::uint16_t r = 0; r < numRegions; ++r) {
            const auto nets = legacy.getNeuralNetworkIndicesForMeshRegion(m, r);
            const std::uint32_t key = (static_cast<std::uint32_t>(m) << 16) | r;
            const auto regionIt = regionIndexByMeshRegion.find(key);
            if (regionIt == regionIndexByMeshRegion.end()) {
                continue;
            }
            for (std::size_t i = 0; i < nets.size(); ++i) {
                if (nets[i] < numNets) {
                    regionsByGlobalNet[nets[i]].push_back(NetRegion{regionIt->second, m, r});
                }
            }
        }
    }
    // Ext: (T, S, extOpIdx) -> the scatter group index (kNoGroup = not a
    // scatter).
    const std::uint32_t kNoGroup = 0xFFFFFFFFu;
    auto groupByExtOp = impl::makeVec<pma::Vector<pma::Vector<std::uint32_t>>>(alloc);
    // Legacy: one scatter group per net in ascending global net order. Ext:
    // one group per Scatter op in (set, op) order.
    if (isLegacyMode) {
        groups.reserve(numNets);
        for (std::uint16_t g = 0; g < numNets; ++g) {
            const auto outputs = legacy.getNeuralNetworkOutputIndices(g);
            char nameBuf[32];
            std::snprintf(nameBuf, sizeof(nameBuf), "scatter_%u", g);
            groups.push_back(ScatterGroup{pma::Vector<GroupOp>{alloc}});
            buildScatterGroup(outputs,
                              netActiveLods[g],
                              LegacyRows{nullptr, 0u, 0u, 0u, 0u, outputs.size()},
                              nameBuf,
                              groups.back());
        }
    } else {
        const std::uint16_t numMLTypesExt = ext.getMLTypeCount();
        groupByExtOp.resize(numMLTypesExt);
        std::size_t numScatterOps = 0;
        for (std::uint16_t T = 0; T < numMLTypesExt; ++T) {
            for (std::uint16_t S = 0; S < ext.getMLOperationSetCount(T); ++S) {
                for (std::uint16_t O = 0; O < ext.getMLOperationCount(T, S); ++O) {
                    if (ext.getMLOperationType(T, S, O) == dna::MachineLearnedBehaviorOperationType::Scatter) {
                        ++numScatterOps;
                    }
                }
            }
        }
        groups.reserve(numScatterOps);
        // Graph and sorted dependency edges -> the first scatter op of the
        // current span over them, one past the latest one's last position
        // and whether any of the span pairs an output.
        struct SharedScatter {
            impl::String name;
            std::uint32_t end;
            bool paired;
        };
        auto sharedScatters = impl::makeVec<SharedScatter>(alloc);
        auto sharedScatterOf = impl::makeHashed<impl::StringIndexMap>(alloc);
        for (std::uint16_t T = 0; T < numMLTypesExt; ++T) {
            const std::uint16_t numOpSets = ext.getMLOperationSetCount(T);
            groupByExtOp[T].resize(numOpSets);
            for (std::uint16_t S = 0; S < numOpSets; ++S) {
                const std::uint16_t numOps = ext.getMLOperationCount(T, S);
                groupByExtOp[T][S].assign(numOps, kNoGroup);
                for (std::uint16_t O = 0; O < numOps; ++O) {
                    if (ext.getMLOperationType(T, S, O) == dna::MachineLearnedBehaviorOperationType::Scatter) {
                        const auto p = ext.getMLOperationParameters(T, S, O);
                        auto outputs = impl::makeVec<std::uint16_t>(alloc);
                        outputs.reserve(p.size());
                        for (std::size_t k = 0; k < p.size(); ++k) {
                            outputs.push_back(static_cast<std::uint16_t>(p[k]));
                        }
                        char nameBuf[32];
                        std::snprintf(nameBuf, sizeof(nameBuf), "scatter_%u_%u", S, O);
                        groupByExtOp[T][S][O] = static_cast<std::uint32_t>(groups.size());
                        groups.push_back(ScatterGroup{pma::Vector<GroupOp>{alloc}});
                        const std::uint32_t offset = scatterConcatenationOffset(reader, T, S, O);
                        buildScatterGroup(av::ConstArrayView<std::uint16_t>{outputs.data(), outputs.size()},
                                          extOpActive[T][S][O],
                                          LegacyRows{&reader, T, S, O, offset, p.size()},
                                          nameBuf,
                                          groups.back());
                        {
                            std::uint16_t mlpSet = 0;
                            std::uint16_t mlpOp = 0;
                            const bool produced = firstMLPDependencyOf(reader, T, S, O, mlpSet, mlpOp);
                            // The distinct producers, entries naming one
                            // repeatedly counted once, and the entries naming
                            // an MLP op that is no producer: how many, and
                            // the first.
                            auto mlps = impl::makeVec<std::uint32_t>(alloc);
                            std::uint32_t numNamingLater = 0;
                            std::uint16_t laterSet = 0;
                            std::uint16_t laterOp = 0;
                            visitMLPDependencies(reader,
                                                 T,
                                                 S,
                                                 O,
                                                 [&](std::size_t, std::uint16_t depSet, std::uint16_t depOp, bool producer) {
                                                     if (producer) {
                                                         mlps.push_back((static_cast<std::uint32_t>(depSet) << 16u) | depOp);
                                                     } else if (numNamingLater++ == 0u) {
                                                         laterSet = depSet;
                                                         laterOp = depOp;
                                                     }
                                                 });
                            std::sort(mlps.begin(), mlps.end());
                            const std::uint32_t numMLPs =
                                static_cast<std::uint32_t>(std::unique(mlps.begin(), mlps.end()) - mlps.begin());
                            if (produced && numNamingLater != 0u) {
                                char note[352];
                                std::snprintf(note,
                                              sizeof(note),
                                              "ML scatter %s: dependency entries naming an MLP operation in its own set "
                                              "or later: %u, the first (set %u, op %u), beside its producer (set %u, op "
                                              "%u); the evaluator has not run those operations when it writes the "
                                              "scatter, so they feed nothing; the entries are left out of the stored "
                                              "dependencies",
                                              nameBuf,
                                              static_cast<unsigned>(numNamingLater),
                                              static_cast<unsigned>(laterSet),
                                              static_cast<unsigned>(laterOp),
                                              static_cast<unsigned>(mlpSet),
                                              static_cast<unsigned>(mlpOp));
                                addNote(report, Report::Code::MLScatterNamesLaterNetworks, note);
                            }
                            if (!produced && numNamingLater != 0u) {
                                char note[320];
                                std::snprintf(note,
                                              sizeof(note),
                                              "ML scatter %s: names MLP operations only in its own set or later, the "
                                              "first (set %u, op %u); the evaluator has run none of them when it writes "
                                              "the scatter, so no network writes its outputs; the rows read positions "
                                              "from 0, every output at every LOD",
                                              nameBuf,
                                              static_cast<unsigned>(laterSet),
                                              static_cast<unsigned>(laterOp));
                                addNote(report, Report::Code::MLScatterNamesLaterNetworks, note);
                            }
                            if (numMLPs > 1u) {
                                char note[320];
                                std::snprintf(note,
                                              sizeof(note),
                                              "ML scatter %s: names %u MLP operations among its dependencies; DNA3 holds "
                                              "one producer per scatter, so the rows read the output vector of the first, "
                                              "operation (set %u, op %u), whose row prefix places them; what the other MLP "
                                              "operations write is dropped",
                                              nameBuf,
                                              static_cast<unsigned>(numMLPs),
                                              static_cast<unsigned>(mlpSet),
                                              static_cast<unsigned>(mlpOp));
                                addNote(report, Report::Code::MLScatterNamesSeveralNetworks, note);
                            }
                            // The evaluator writes an MLP's outputs up to its
                            // network's width; a scatter reaching past it has rows
                            // no LOD computes.
                            std::size_t networkOutputs = 0;
                            if (produced && numMLPOutputsOf(reader, T, mlpSet, mlpOp, networkOutputs) &&
                                static_cast<std::size_t>(offset) + p.size() > networkOutputs) {
                                char note[320];
                                std::snprintf(note,
                                              sizeof(note),
                                              "ML scatter %s: writes %u outputs from position %u of MLP operation (set %u, op "
                                              "%u), whose network produces %u; the evaluator never writes positions %u..%u, so "
                                              "their rows have no LOD that computes them",
                                              nameBuf,
                                              static_cast<unsigned>(p.size()),
                                              static_cast<unsigned>(offset),
                                              static_cast<unsigned>(mlpSet),
                                              static_cast<unsigned>(mlpOp),
                                              static_cast<unsigned>(networkOutputs),
                                              static_cast<unsigned>(std::max<std::size_t>(offset, networkOutputs)),
                                              static_cast<unsigned>(offset + p.size() - 1u));
                                addNote(report, Report::Code::MLScatterOutputsPastNetworkWidth, note);
                            }
                            // The legacy evaluator writes the scatter's outputs by
                            // its MLP's listing and never reads the scatter's; the
                            // rows follow the scatter's (its declared activity), so
                            // a rig whose two listings differ at a LOD the MLP's
                            // rows reach the scatter's outputs at is reported - not
                            // for a LOD the scatter alone lists where no output of
                            // it lands, which its listing repair covers.
                            const auto landsAt = [&](std::uint16_t L) {
                                for (const auto& op : groups.back().ops) {
                                    if (std::binary_search(op.active.begin(), op.active.end(), L)) {
                                        return true;
                                    }
                                }
                                return false;
                            };
                            bool listingsDisagree = false;
                            for (std::uint16_t L = 0; produced && L < numLODs && !listingsDisagree; ++L) {
                                const auto& scatterLods = extOpActive[T][S][O];
                                const auto& mlpLods = extOpActive[T][mlpSet][mlpOp];
                                const bool scatterListed = std::binary_search(scatterLods.begin(), scatterLods.end(), L);
                                listingsDisagree = scatterListed != std::binary_search(mlpLods.begin(), mlpLods.end(), L) &&
                                                   scatterOutputsAtLod(reader, T, S, O, L, p.size()) != 0u &&
                                                   (!scatterListed || landsAt(L));
                            }
                            if (listingsDisagree) {
                                char scatterLods[64];
                                char mlpLods[64];
                                impl::listingText(extOpActive[T][S][O], scatterLods);
                                impl::listingText(extOpActive[T][mlpSet][mlpOp], mlpLods);
                                char note[512];
                                std::snprintf(note,
                                              sizeof(note),
                                              "ML scatter %s: malformed DNA - listed at LODs [%s] while the MLP operation (set "
                                              "%u, op %u) it reads is listed at LODs [%s]; the legacy evaluator writes the "
                                              "scatter's outputs wherever the MLP runs, the rows follow the scatter's listing",
                                              nameBuf,
                                              scatterLods,
                                              static_cast<unsigned>(mlpSet),
                                              static_cast<unsigned>(mlpOp),
                                              mlpLods);
                                addNote(report, Report::Code::MLScatterListedApartFromNetwork, note);
                            }
                            // A row reads one position, the last copy's; a row
                            // prefix ending inside the copies leaves the evaluator
                            // an earlier copy's value for the outputs the last
                            // copy does not reach there - a source no row can hold.
                            std::uint32_t entries = 0;
                            std::uint32_t firstOffset = 0;
                            if (produced) {
                                visitConcatenatedScatters(reader,
                                                          T,
                                                          mlpSet,
                                                          mlpOp,
                                                          [&](std::uint16_t set, std::uint16_t op, std::uint32_t at) {
                                                              if (set == S && op == O) {
                                                                  firstOffset = entries == 0u ? at : firstOffset;
                                                                  ++entries;
                                                              }
                                                          });
                            }
                            for (std::size_t i = 0; entries > 1u && i < extOpActive[T][S][O].size(); ++i) {
                                const std::uint16_t L = static_cast<std::uint16_t>(extOpActive[T][S][O][i]);
                                const std::size_t end = static_cast<std::size_t>(offset) + p.size();
                                const std::size_t rows = mlpOutputRowsAtLod(reader, T, mlpSet, mlpOp, L, end);
                                if (rows <= firstOffset || rows >= end) {
                                    continue;
                                }
                                char note[512];
                                std::snprintf(note,
                                              sizeof(note),
                                              "ML scatter %s: names the MLP operation (set %u, op %u) in %u dependency entries "
                                              "and the MLP's %u-row prefix at LOD %u ends inside the copies of its parameters "
                                              "(positions %u..%u); the legacy evaluator leaves an earlier copy's value in the "
                                              "outputs the last copy does not reach there, the rows read the last copy; dropped",
                                              nameBuf,
                                              static_cast<unsigned>(mlpSet),
                                              static_cast<unsigned>(mlpOp),
                                              static_cast<unsigned>(entries),
                                              static_cast<unsigned>(rows),
                                              static_cast<unsigned>(L),
                                              static_cast<unsigned>(firstOffset),
                                              static_cast<unsigned>(end - 1u));
                                addNote(report, Report::Code::MLScatterNetworkNamedRepeatedly, note);
                                break;
                            }
                        }
                        // Scatters of one graph over one dependency list, each
                        // starting where the one before ends in their network's
                        // output vector, are one scatter per network to the export
                        // once any pairs an output: the paired rows and the
                        // controls fold over the concatenated positions. A gap
                        // starts a span anew. The list is the one the export
                        // groups by: the stored entries naming an operation, a
                        // null id none.
                        {
                            std::size_t numDeps = 0;
                            auto edges = impl::makeVec<std::uint32_t>(alloc);
                            visitStoredMLDependencies(ext, T, S, O, [&](std::uint16_t depSet, std::uint16_t depOp) {
                                ++numDeps;
                                if (countsMLOperation(ext, T, depSet, depOp)) {
                                    edges.push_back((static_cast<std::uint32_t>(depSet) << 16u) | depOp);
                                }
                            });
                            std::sort(edges.begin(), edges.end());
                            char graphBuf[16];
                            std::snprintf(graphBuf, sizeof(graphBuf), "%u:", static_cast<unsigned>(T));
                            auto key = impl::makeString(graphBuf, std::strlen(graphBuf), alloc);
                            for (const auto edge : edges) {
                                char edgeBuf[16];
                                std::snprintf(edgeBuf, sizeof(edgeBuf), "%u,", edge);
                                key += edgeBuf;
                            }
                            bool paired = false;
                            for (const auto& op : groups.back().ops) {
                                paired = paired || op.type == dna3::MLOperationType::TransformScatter;
                            }
                            const std::uint32_t end = offset + static_cast<std::uint32_t>(p.size());
                            const auto sharedIt = sharedScatterOf.find(key);
                            if (sharedIt == sharedScatterOf.end()) {
                                const std::uint32_t index = static_cast<std::uint32_t>(sharedScatters.size());
                                sharedScatterOf.emplace(key, index);
                                sharedScatters.push_back(
                                    SharedScatter{impl::makeString(nameBuf, std::strlen(nameBuf), alloc), end, paired});
                            } else {
                                SharedScatter& shared = sharedScatters[sharedIt->second];
                                if (numDeps == 0u || offset != shared.end) {
                                    shared.name = impl::makeString(nameBuf, std::strlen(nameBuf), alloc);
                                    shared.paired = paired;
                                } else {
                                    if (paired || shared.paired) {
                                        char note[384];
                                        std::snprintf(note,
                                                      sizeof(note),
                                                      "ML scatters %s and %s consume the same "
                                                      "operations; DNA3 holds one scatter per network, so the export emits "
                                                      "their paired outputs and controls as one scatter over the concatenated "
                                                      "positions",
                                                      shared.name.c_str(),
                                                      nameBuf);
                                        addNote(report, Report::Code::MLScattersConsumeSameOperations, note);
                                    }
                                    shared.paired = shared.paired || paired;
                                }
                                shared.end = end;
                            }
                        }
                    }
                }
            }
        }
    }
    for (std::uint16_t g = 0; g < unlistedRows.size(); ++g) {
        if (unlistedRows[g] == 0u) {
            continue;
        }
        const auto jointName = def.getJointName(g);
        char note[320];
        std::snprintf(note,
                      sizeof(note),
                      "joint %u (%.*s): malformed DNA - the legacy computes %u ML scatter row(s) for a joint it lists at no "
                      "LOD; the rows are kept, the joint resident where its descendants are listed",
                      static_cast<unsigned>(g),
                      static_cast<int>(std::min<std::size_t>(jointName.size(), 128u)),
                      jointName.data(),
                      static_cast<unsigned>(unlistedRows[g]));
        addNote(report, Report::Code::MLScatterJointListedAtNoLOD, note);
    }
    if (dualOutputs != 0u) {
        char note[224];
        std::snprintf(note,
                      sizeof(note),
                      "mlJoints: %u ML joint outputs are also referenced outside the ML layer; each keeps "
                      "its MLControl beside the TransformScatter output through a ControlScatter twin",
                      static_cast<unsigned>(dualOutputs));
        addNote(report, Report::Code::MLJointOutputsTwinnedAsControlScatter, note);
    }

    // Ext: (T, S, O) -> the Network ops an MLP op's network is stored as, in
    // assignment order, none for any other op. A network is cut where its
    // MLP is listed, it carries no mask, every op naming it is a scatter
    // naming it alone, its last layer has a row, one weight vector per row
    // as wide as the layer before it, every row a scatter reads exists, a
    // listed chunk reads one and the rows are stored in more than one unit.
    auto spansByExtOp = impl::makeVec<pma::Vector<pma::Vector<pma::Vector<NetworkSpan>>>>(alloc);
    const auto unlisted = impl::makeVec<n2io::UnitId>(alloc);
    // Whether chunk `a` is coarser than `b`, the chunk that states no LOD being the finest.
    const auto coarserThan = [&](std::uint16_t a, std::uint16_t b) { return a != noLODChunk && (b == noLODChunk || b < a); };
    // The chunk of every row of a network the scatter groups `readerGroups`
    // read, `chunkOfRow` sized to its rows: false when a scatter reads a row
    // the network lacks or no listed chunk reads one.
    const auto placeRows = [&](const pma::Vector<std::uint32_t>& readerGroups, pma::Vector<std::uint16_t>& chunkOfRow) -> bool {
        const std::size_t numRows = chunkOfRow.size();
        std::fill(chunkOfRow.begin(), chunkOfRow.end(), noLODChunk);
        for (const auto groupIndex : readerGroups) {
            for (const auto& op : groups[groupIndex].ops) {
                for (const auto source : op.sources) {
                    if (source >= numRows) {
                        return false;
                    }
                    if (coarserThan(op.chunk, chunkOfRow[source])) {
                        chunkOfRow[source] = op.chunk;
                    }
                }
            }
        }
        // Under the two row rules row r sits no finer than any row from the
        // lowest row they lead to from it - through the rows behind it and
        // the rotations any of them is part of - and takes the coarsest
        // chunk read from there on, the least coarsening satisfying both.
        // `reachOfRow[r]` is the lowest row one such step leads to.
        pma::Vector<std::uint32_t> reachOfRow(numRows, std::uint32_t{0}, alloc);
        for (std::size_t r = 0; r < numRows; ++r) {
            reachOfRow[r] = static_cast<std::uint32_t>(r);
        }
        struct JointRow {
            std::uint32_t joint;
            std::uint32_t row;
        };
        auto rotationRows = impl::makeVec<JointRow>(alloc);
        for (const auto groupIndex : readerGroups) {
            for (const auto& op : groups[groupIndex].ops) {
                if (op.type != dna3::MLOperationType::TransformScatter) {
                    continue;
                }
                rotationRows.clear();
                for (std::size_t i = 0; i < op.sources.size(); ++i) {
                    if (inFamily(op.attributes[i], dna3::JointAttribute::EulerX, 7u)) {
                        rotationRows.push_back(JointRow{op.outputs[i].ordinal(), op.sources[i]});
                    }
                }
                std::sort(rotationRows.begin(), rotationRows.end(), [](const JointRow& a, const JointRow& b) {
                    return a.joint != b.joint ? a.joint < b.joint : a.row < b.row;
                });
                for (std::size_t first = 0, k = 0; k < rotationRows.size(); ++k) {
                    first = rotationRows[k].joint == rotationRows[first].joint ? first : k;
                    auto& reach = reachOfRow[rotationRows[k].row];
                    reach = std::min(reach, rotationRows[first].row);
                }
            }
        }
        for (std::size_t r = numRows - 1u; r-- > 0u;) {
            reachOfRow[r] = std::min(reachOfRow[r], reachOfRow[r + 1u]);
            if (coarserThan(chunkOfRow[r + 1u], chunkOfRow[r])) {
                chunkOfRow[r] = chunkOfRow[r + 1u];
            }
        }
        // Lowest row first: the row a step leads to holds its final chunk,
        // the further steps from it taken.
        for (std::size_t r = 1u; r < numRows; ++r) {
            chunkOfRow[r] = chunkOfRow[reachOfRow[r]];
        }
        if (chunkOfRow[0u] == noLODChunk) {
            return false;
        }
        for (std::size_t r = 1u; r < numRows; ++r) {
            if (chunkOfRow[r] == noLODChunk) {
                chunkOfRow[r] = chunkOfRow[r - 1u];
            }
        }
        return true;
    };
    // Ext: (T, S, O) -> the ops naming it among their stored dependencies,
    // each once, as set << 16 | op.
    auto readersOfExtOp = impl::makeVec<pma::Vector<pma::Vector<pma::Vector<std::uint32_t>>>>(alloc);
    if (!isLegacyMode) {
        const std::uint16_t tc = ext.getMLTypeCount();
        readersOfExtOp.resize(tc);
        for (std::uint16_t T = 0; T < tc; ++T) {
            const std::uint16_t numSets = ext.getMLOperationSetCount(T);
            readersOfExtOp[T].resize(numSets);
            for (std::uint16_t S = 0; S < numSets; ++S) {
                readersOfExtOp[T][S].resize(ext.getMLOperationCount(T, S));
            }
            for (std::uint16_t RS = 0; RS < numSets; ++RS) {
                for (std::uint16_t RO = 0; RO < ext.getMLOperationCount(T, RS); ++RO) {
                    const std::uint32_t key = (static_cast<std::uint32_t>(RS) << 16u) | RO;
                    visitStoredMLDependencies(ext, T, RS, RO, [&](std::uint16_t depSet, std::uint16_t depOp) {
                        if (depSet >= numSets || depOp >= readersOfExtOp[T][depSet].size()) {
                            return;
                        }
                        auto& readers = readersOfExtOp[T][depSet][depOp];
                        if (readers.empty() || readers.back() != key) {
                            readers.push_back(key);
                        }
                    });
                }
            }
        }
    }
    if (!isLegacyMode) {
        const std::uint16_t tc = ext.getMLTypeCount();
        spansByExtOp.resize(tc);
        for (std::uint16_t T = 0; T < tc; ++T) {
            const std::uint16_t numSets = ext.getMLOperationSetCount(T);
            spansByExtOp[T].resize(numSets);
            for (std::uint16_t S = 0; S < numSets; ++S) {
                spansByExtOp[T][S].resize(ext.getMLOperationCount(T, S));
            }
        }
        auto readerGroups = impl::makeVec<std::uint32_t>(alloc);
        auto chunkOfRow = impl::makeVec<std::uint16_t>(alloc);
        auto pieceOfRow = impl::makeVec<std::uint32_t>(alloc);
        for (std::uint16_t T = 0; T < tc; ++T) {
            const std::uint16_t numSets = ext.getMLOperationSetCount(T);
            for (std::uint16_t S = 0; S < numSets; ++S) {
                for (std::uint16_t O = 0; O < ext.getMLOperationCount(T, S); ++O) {
                    if (ext.getMLOperationType(T, S, O) != dna::MachineLearnedBehaviorOperationType::MLP) {
                        continue;
                    }
                    const auto p = ext.getMLOperationParameters(T, S, O);
                    if (p.size() == 0u || p[0] >= numNets) {
                        continue;
                    }
                    const std::uint16_t g = static_cast<std::uint16_t>(p[0]);
                    const std::uint16_t numLayers = legacy.getNeuralNetworkLayerCount(g);
                    auto& spans = spansByExtOp[T][S][O];
                    spans.push_back(NetworkSpan{ownerOf(extOpActive[T][S][O]), 0u, numLayers, 0u, 0xFFFFFFFFu});
                    if (extOpActive[T][S][O].empty() || numLayers == 0u || !regionsByGlobalNet[g].empty()) {
                        continue;
                    }
                    const std::uint16_t lastLayer = static_cast<std::uint16_t>(numLayers - 1u);
                    const std::size_t numRows = legacy.getNeuralNetworkLayerBiases(g, lastLayer).size();
                    const std::size_t numWeights = legacy.getNeuralNetworkLayerWeights(g, lastLayer).size();
                    if (numRows == 0u || numWeights % numRows != 0u ||
                        (lastLayer != 0u &&
                         legacy.getNeuralNetworkLayerBiases(g, static_cast<std::uint16_t>(lastLayer - 1u)).size() !=
                             numWeights / numRows)) {
                        continue;
                    }
                    bool cut = true;
                    readerGroups.clear();
                    for (const auto readerKey : readersOfExtOp[T][S][O]) {
                        const std::uint16_t RS = static_cast<std::uint16_t>(readerKey >> 16u);
                        const std::uint16_t RO = static_cast<std::uint16_t>(readerKey & 0xFFFFu);
                        std::size_t numStored = 0;
                        visitStoredMLDependencies(ext, T, RS, RO, [&numStored](std::uint16_t, std::uint16_t) { ++numStored; });
                        cut = groupByExtOp[T][RS][RO] != kNoGroup && numStored == 1u;
                        if (!cut) {
                            break;
                        }
                        readerGroups.push_back(groupByExtOp[T][RS][RO]);
                    }
                    chunkOfRow.resize(numRows);
                    if (!cut || !placeRows(readerGroups, chunkOfRow)) {
                        continue;
                    }
                    if (std::adjacent_find(chunkOfRow.begin(), chunkOfRow.end(), std::not_equal_to<std::uint16_t>{}) ==
                        chunkOfRow.end()) {
                        continue;
                    }
                    spans.clear();
                    if (lastLayer != 0u) {
                        spans.push_back(NetworkSpan{chunkOfRow[0u], 0u, lastLayer, 0u, 0xFFFFFFFFu});
                    }
                    const std::uint32_t firstPiece = static_cast<std::uint32_t>(spans.size());
                    pieceOfRow.assign(numRows, firstPiece);
                    for (std::size_t r = 0; r < numRows; ++r) {
                        if (r != 0u && chunkOfRow[r] == chunkOfRow[r - 1u]) {
                            ++spans.back().numRows;
                        } else {
                            spans.push_back(NetworkSpan{chunkOfRow[r], lastLayer, 1u, static_cast<std::uint32_t>(r), 1u});
                        }
                        pieceOfRow[r] = static_cast<std::uint32_t>(spans.size() - 1u);
                    }
                    // Each scatter op becomes one op per piece its rows read,
                    // in piece order where it stood; one without rows stays,
                    // naming the first piece.
                    for (const auto groupIndex : readerGroups) {
                        auto& group = groups[groupIndex];
                        auto ops = impl::makeVec<GroupOp>(alloc);
                        for (auto& op : group.ops) {
                            if (op.sources.empty()) {
                                op.producerOp = firstPiece;
                                ops.push_back(std::move(op));
                                continue;
                            }
                            for (std::uint32_t piece = firstPiece; piece < spans.size(); ++piece) {
                                GroupOp part{op.type,
                                             op.active,
                                             pma::Vector<n2io::PersistentId>{alloc},
                                             pma::Vector<dna3::JointAttribute>{alloc},
                                             pma::Vector<std::uint32_t>{alloc},
                                             op.chunk,
                                             piece};
                                for (std::size_t i = 0; i < op.sources.size(); ++i) {
                                    if (pieceOfRow[op.sources[i]] != piece) {
                                        continue;
                                    }
                                    part.outputs.push_back(op.outputs[i]);
                                    if (op.type == dna3::MLOperationType::TransformScatter) {
                                        part.attributes.push_back(op.attributes[i]);
                                    }
                                    part.sources.push_back(op.sources[i] - spans[piece].firstRow);
                                }
                                if (!part.sources.empty()) {
                                    ops.push_back(std::move(part));
                                }
                            }
                        }
                        group.ops = std::move(ops);
                    }
                }
            }
        }
    }

    // Ext: (T, S, O) -> the chunk of an op that is no scatter. An op read
    // by others sits in the coarsest chunk among them - a scatter's rows, a
    // network's first piece - and is listed where one of them is: a listing
    // naming a LOD none of them is listed at is malformed and repaired
    // under one Repair entry per op, an op left with no LOD going to the
    // chunk that states no LOD - but a listing none of whose LODs a reader is listed at
    // is kept whole beside a reader in a listed chunk, the op stored with
    // its readers all the same, under one Repair entry. The legacy
    // evaluator gathers an MLP's inputs from its Gather dependencies'
    // parameters wherever the MLP is listed and never reads a Gather's
    // listing, so a Gather is also listed wherever an MLP reading it is,
    // under that one entry. An op nothing reads, one listed at no LOD and
    // an MLP whose network carries a mask stay in the chunk of their
    // listing, as does an op of a dependency cycle or feeding one, a Gather
    // among them still taking its MLPs' LODs.
    auto chunkByExtOp = impl::makeVec<pma::Vector<pma::Vector<std::uint16_t>>>(alloc);
    if (!isLegacyMode) {
        const std::uint16_t tc = ext.getMLTypeCount();
        auto placed = impl::makeVec<pma::Vector<pma::Vector<std::uint8_t>>>(alloc);
        chunkByExtOp.resize(tc);
        placed.resize(tc);
        for (std::uint16_t T = 0; T < tc; ++T) {
            const std::uint16_t numSets = ext.getMLOperationSetCount(T);
            chunkByExtOp[T].resize(numSets);
            placed[T].resize(numSets);
            for (std::uint16_t S = 0; S < numSets; ++S) {
                const std::uint16_t numOps = ext.getMLOperationCount(T, S);
                chunkByExtOp[T][S].resize(numOps);
                placed[T][S].resize(numOps);
                for (std::uint16_t O = 0; O < numOps; ++O) {
                    chunkByExtOp[T][S][O] = ownerOf(extOpActive[T][S][O]);
                    placed[T][S][O] = groupByExtOp[T][S][O] != kNoGroup ? 1u : 0u;
                }
            }
        }
        const auto insertLods = [](pma::Vector<n2io::UnitId>& into, const pma::Vector<n2io::UnitId>& lods) {
            for (const auto L : lods) {
                const auto at = std::lower_bound(into.begin(), into.end(), L);
                if (at == into.end() || *at != L) {
                    into.insert(at, L);
                }
            }
        };
        auto used = impl::makeVec<n2io::UnitId>(alloc);
        auto mlpLods = impl::makeVec<n2io::UnitId>(alloc);
        // Places op (S, O) of type T once every op reading it is placed, or
        // regardless with `unplacedReaders`; false while it must wait.
        const auto place = [&](std::uint16_t T, std::uint16_t S, std::uint16_t O, bool unplacedReaders) -> bool {
            const auto opType = ext.getMLOperationType(T, S, O);
            const bool gather = opType == dna::MachineLearnedBehaviorOperationType::Gather;
            const auto& readers = readersOfExtOp[T][S][O];
            std::uint16_t chunk = noLODChunk;
            used.clear();
            mlpLods.clear();
            char mlpText[192];
            std::size_t mlpTextAt = 0;
            std::size_t numMLPs = 0;
            for (const auto readerKey : readers) {
                const std::uint16_t RS = static_cast<std::uint16_t>(readerKey >> 16u);
                const std::uint16_t RO = static_cast<std::uint16_t>(readerKey & 0xFFFFu);
                if (placed[T][RS][RO] == 0u && !unplacedReaders) {
                    return false;
                }
                if (groupByExtOp[T][RS][RO] != kNoGroup) {
                    for (const auto& op : groups[groupByExtOp[T][RS][RO]].ops) {
                        if (!op.sources.empty() && coarserThan(op.chunk, chunk)) {
                            chunk = op.chunk;
                        }
                        insertLods(used, op.active);
                    }
                    continue;
                }
                if (coarserThan(chunkByExtOp[T][RS][RO], chunk)) {
                    chunk = chunkByExtOp[T][RS][RO];
                }
                insertLods(used, extOpActive[T][RS][RO]);
                if (gather && ext.getMLOperationType(T, RS, RO) == dna::MachineLearnedBehaviorOperationType::MLP) {
                    insertLods(mlpLods, extOpActive[T][RS][RO]);
                    const int n = std::snprintf(mlpText + mlpTextAt,
                                                sizeof(mlpText) - mlpTextAt,
                                                "%s(set %u, op %u)",
                                                numMLPs == 0u ? "" : ", ",
                                                static_cast<unsigned>(RS),
                                                static_cast<unsigned>(RO));
                    mlpTextAt = std::min(sizeof(mlpText) - 1u, mlpTextAt + static_cast<std::size_t>(n < 0 ? 0 : n));
                    ++numMLPs;
                }
            }
            mlpText[mlpTextAt] = '\0';
            placed[T][S][O] = 1u;
            const auto p = ext.getMLOperationParameters(T, S, O);
            const bool network = opType == dna::MachineLearnedBehaviorOperationType::MLP && p.size() != 0u && p[0] < numNets;
            auto& listed = extOpActive[T][S][O];
            auto repaired = impl::makeVec<n2io::UnitId>(alloc);
            auto unused = impl::makeVec<n2io::UnitId>(alloc);
            for (const auto L : listed) {
                (std::binary_search(used.begin(), used.end(), L) ? repaired : unused).push_back(L);
            }
            const std::size_t kept = repaired.size();
            insertLods(repaired, mlpLods);
            const bool gained = repaired.size() != kept;
            const bool stays = unplacedReaders || readers.empty() || (listed.empty() && !gained) ||
                               (network && !regionsByGlobalNet[p[0]].empty());
            // The listing kept whole states other LODs than its readers',
            // not unused ones beside used ones, and a network listed at no
            // LOD in a listed chunk would be a piece.
            const bool drops = !stays && !unused.empty() && (!repaired.empty() || chunk == noLODChunk);
            if (!drops && !gained) {
                if (!stays) {
                    chunkByExtOp[T][S][O] = chunk;
                    if (!unused.empty()) {
                        char before[64];
                        char usedText[64];
                        impl::listingText(listed, before);
                        impl::listingText(used, usedText);
                        char note[512];
                        std::snprintf(
                            note,
                            sizeof(note),
                            "ML %s (set %u, op %u): malformed DNA - listed at LODs [%s] while the operations reading it "
                            "are listed at LODs [%s]; the operation is stored where it is read, its listing kept",
                            gather                                                    ? "gather"
                            : opType == dna::MachineLearnedBehaviorOperationType::MLP ? "network"
                                                                                      : "weighted sum",
                            static_cast<unsigned>(S),
                            static_cast<unsigned>(O),
                            before,
                            usedText);
                        addNote(report, Report::Code::MLOperationListedApartFromReaders, note);
                    }
                }
            } else {
                char before[64];
                char after[64];
                impl::listingText(listed, before);
                char note[768];
                if (drops) {
                    char unusedText[64];
                    impl::listingText(unused, unusedText);
                    impl::listingText(repaired, after);
                    std::snprintf(note,
                                  sizeof(note),
                                  "ML %s (set %u, op %u): malformed DNA - listed at LODs [%s] while no operation reading it is "
                                  "listed at LODs [%s]; the operation is stored where it is read and listed at LODs [%s]",
                                  gather                                                    ? "gather"
                                  : opType == dna::MachineLearnedBehaviorOperationType::MLP ? "network"
                                                                                            : "weighted sum",
                                  static_cast<unsigned>(S),
                                  static_cast<unsigned>(O),
                                  before,
                                  unusedText,
                                  after);
                    addNote(report, Report::Code::MLOperationListedWhereUnused, note);
                    listed = std::move(repaired);
                } else {
                    char mlpLodsText[64];
                    impl::listingText(mlpLods, mlpLodsText);
                    insertLods(listed, mlpLods);
                    impl::listingText(listed, after);
                    std::snprintf(note,
                                  sizeof(note),
                                  "ML gather (set %u, op %u): malformed DNA - listed at LODs [%s] while the MLP operation%s %s "
                                  "reading it %s listed at LODs [%s]; the legacy evaluator gathers an MLP's inputs wherever the "
                                  "MLP runs, so the gather is listed at LODs [%s]",
                                  static_cast<unsigned>(S),
                                  static_cast<unsigned>(O),
                                  before,
                                  numMLPs == 1u ? "" : "s",
                                  mlpText,
                                  numMLPs == 1u ? "is" : "are",
                                  mlpLodsText,
                                  after);
                    addNote(report, Report::Code::MLGatherListedShortOfNetwork, note);
                }
                chunkByExtOp[T][S][O] = stays ? ownerOf(listed) : chunk;
            }
            if (network && spansByExtOp[T][S][O].size() == 1u) {
                spansByExtOp[T][S][O][0u].chunk = chunkByExtOp[T][S][O];
            }
            return true;
        };
        for (std::uint16_t T = 0; T < tc; ++T) {
            const std::uint16_t numSets = ext.getMLOperationSetCount(T);
            for (bool progressed = true; progressed;) {
                progressed = false;
                // Readers sit in later sets as a rule: those first.
                for (std::uint16_t S = numSets; S-- > 0u;) {
                    for (std::uint16_t O = 0; O < ext.getMLOperationCount(T, S); ++O) {
                        progressed = (placed[T][S][O] == 0u && place(T, S, O, false)) || progressed;
                    }
                }
            }
            for (std::uint16_t S = 0; S < numSets; ++S) {
                for (std::uint16_t O = 0; O < ext.getMLOperationCount(T, S); ++O) {
                    if (placed[T][S][O] == 0u) {
                        place(T, S, O, true);
                    }
                }
            }
        }
    }

    // Every op names its graph through mlGraphIds and is authored in DNA-ext
    // (set, op) order, which its ordinal records. Graph rank == mlTypeIndex
    // comes from ASSIGNMENT ORDER (ordinals are global counters). Deps are
    // op PIDs. The graph table is rig-global: a graph runs wherever an op
    // naming it does.
    auto authorGraph = [&](const char* name, std::size_t nameLen, n2io::PersistentId& id) {
        std::uint32_t slot = 0;
        {
            auto view = fragment.mlGraphs();
            auto ids = view.ids();
            slot = static_cast<std::uint32_t>(ids.length());
            if (!ids.resize(slot + 1u)) {
                return passRefused("dnaMLBehaviorToDNA3", "assigning an ML graph's id");
            }
            if (!view.names().resize(slot + 1u)) {
                return passRefused("dnaMLBehaviorToDNA3", "authoring an ML graph's name");
            }
        }
        {
            auto names = fragment.mlGraphs().names();
            if (!writeStringToBuffer(names[slot], name, nameLen)) {
                return passRefused("dnaMLBehaviorToDNA3", "authoring an ML graph's name");
            }
        }
        id = fragment.mlGraphs().ids()[slot];
        return true;
    };
    // An op naming a mesh region runs at its region's mesh's LOD alone, so
    // the op whose owner LOD is `L` below the axis is stored in the
    // chunk whose set is L alone; every other op in the owner chunk of L.
    if (!opChunks.everyLODHasOwnerChunk()) {
        return passRefused("dnaMLBehaviorToDNA3", "finding the owner chunk of each LOD for an operation");
    }
    for (const auto& regions : regionsByGlobalNet) {
        if (!regions.empty() && !opChunks.everyLODHasOwnChunk()) {
            return passRefused("dnaMLBehaviorToDNA3", "finding the chunk of one LOD alone for an operation naming a mesh region");
        }
    }
    auto placedChunk = [&](std::uint32_t L, const pma::Vector<NetRegion>& regions) -> std::uint32_t {
        return !regions.empty() && L < numLODs ? opChunks.ownChunkOf(L) : opChunks.ownerChunkOf(L);
    };
    // Per chunk, DNA's listing of every op this import appends (after the
    // `opBase` entries the fragment held); a listing that is not the
    // op's placement activity is recorded as its DNA LOD set once every
    // op is placed.
    auto opActiveByChunk = impl::makeVec<pma::Vector<const pma::Vector<n2io::UnitId>*>>(alloc);
    opActiveByChunk.resize(opChunks.length());
    pma::Vector<std::uint32_t> opBase(opChunks.length(), std::uint32_t{0u}, alloc);
    for (std::uint32_t L = 0; L < opChunks.length(); ++L) {
        opBase[L] = static_cast<std::uint32_t>(cfrag.mlOperations(L).ids().length());
    }
    // Null when a column resize refused; the caller refuses the import.
    auto authorOp = [&](std::uint32_t L,
                        n2io::PersistentId graphPid,
                        dna3::MLOperationType type,
                        const pma::Vector<n2io::UnitId>* activeLods,
                        std::uint32_t* outSlot) -> n2io::PersistentId {
        std::uint32_t slot = 0;
        {
            auto view = fragment.mlOperations(L);
            auto ids = view.ids();
            slot = static_cast<std::uint32_t>(ids.length());
            if (!ids.resize(slot + 1u)) {
                return n2io::PersistentId{};
            }
            if (!view.names().resize(slot + 1u)) {
                return n2io::PersistentId{};
            }
            if (!view.mlGraphIds().resize(slot + 1u)) {
                return n2io::PersistentId{};
            }
            if (!view.types().resize(slot + 1u)) {
                return n2io::PersistentId{};
            }
            if (!view.meshRegionIds().resize(slot + 1u)) {
                return n2io::PersistentId{};
            }
            if (!view.dependencyOperationIds().resize(slot + 1u)) {
                return n2io::PersistentId{};
            }
        }
        {
            auto view = fragment.mlOperations(L);
            view.mlGraphIds()[slot] = graphPid;
            view.types()[slot] = type;
        }
        opActiveByChunk[L].push_back(activeLods);
        *outSlot = slot;
        return fragment.mlOperations(L).ids()[slot];
    };
    // The (chunk, slot) of every op row a group authors, representative
    // first, which of the ops its producer is stored as the row reads, and
    // its owner LOD.
    struct AuthoredRow {
        std::uint32_t chunk;
        std::uint32_t slot;
        std::uint32_t producerOp;
        std::uint32_t lod;
    };
    auto authoredRows = impl::makeVec<AuthoredRow>(alloc);
    // The configuration row of scatter op `mlOperationId`, which `op`
    // states, in the op's chunk.
    struct ScatterRow {
        n2io::PersistentId mlOperationId;
        const GroupOp* op;
        std::uint32_t chunk;
    };
    // Per chunk, the rows of the scatter ops authored there, in authoring
    // order.
    auto scatterRowsByChunk = impl::makeVec<pma::Vector<ScatterRow>>(alloc);
    scatterRowsByChunk.resize(opChunks.length());
    // `regions`: the mesh regions the group's network names (placedChunk).
    auto authorGroupRows = [&](const ScatterGroup& group,
                               n2io::PersistentId graphPid,
                               const pma::Vector<NetRegion>& regions,
                               pma::Vector<std::uint32_t>& authored) -> n2io::PersistentId {
        n2io::PersistentId representative{};
        for (std::size_t i = 0; i < group.ops.size(); ++i) {
            const auto& op = group.ops[i];
            const std::uint32_t chunk = placedChunk(op.chunk, regions);
            std::uint32_t slot = 0;
            const auto pid = authorOp(chunk, graphPid, op.type, &op.active, &slot);
            if (pid == n2io::PersistentId{}) {
                return pid;
            }
            scatterRowsByChunk[chunk].push_back(ScatterRow{pid, &op, chunk});
            authored.push_back(static_cast<std::uint32_t>(authoredRows.size()));
            authoredRows.push_back(AuthoredRow{chunk, slot, op.producerOp, op.chunk});
            if (i == 0u) {
                representative = pid;
            }
        }
        return representative;
    };
    // The regions net g is listed under, onto op row (chunk, slot), whose
    // owner LOD is `L`. The mask is the MLP's, so an ext graph's
    // MLP op alone carries them; the mirror's chain is one net's, so all
    // three of its rows do. An operation naming a region runs at the LOD the
    // region's mesh is listed at - the formats' listing of the mesh,
    // whichever chunk an import stored it in, so the mesh's side of the
    // verdict does not follow the import order: one placed at another LOD
    // has no stored form and the import refuses. An operation whose owner is
    // no LOD never runs and is let through.
    auto writeRegionRow = [&](std::uint32_t chunk, std::uint32_t slot, std::uint16_t g, std::uint32_t L) -> bool {
        const auto& list = regionsByGlobalNet[g];
        if (list.empty()) {
            return true;
        }
        const dna3::MLOperationType type = cfrag.mlOperations(chunk).types()[slot];
        for (const NetRegion& listed : list) {
            const std::uint16_t meshUnit = regionMeshUnits[listed.index];
            if (L == noLODChunk || L == meshUnit) {
                continue;
            }
            char meshLod[24];
            if (meshUnit == noLODChunk) {
                std::snprintf(meshLod, sizeof(meshLod), "no LOD");
            } else {
                std::snprintf(meshLod, sizeof(meshLod), "LOD %u", static_cast<unsigned>(meshUnit));
            }
            const auto regionName = legacy.getMeshRegionName(listed.mesh, listed.region);
            std::fprintf(stderr,
                         "importDNABytes: malformed DNA - mesh region %u (%.*s) of mesh %u lists network %u, "
                         "whose %s operation runs down to LOD %u while the mesh is listed at %s; an operation naming a "
                         "region runs down to the LOD of the region's mesh; refusing to convert\n",
                         static_cast<unsigned>(listed.region),
                         static_cast<int>(regionName.size() < 256u ? regionName.size() : 256u),
                         regionName.data() != nullptr ? regionName.data() : "",
                         static_cast<unsigned>(listed.mesh),
                         static_cast<unsigned>(g),
                         mlOperationTypeName(type),
                         static_cast<unsigned>(L),
                         meshLod);
            return false;
        }
        auto rows = fragment.mlOperations(chunk).meshRegionIds();
        auto row = rows[slot];
        if (!row.resize(static_cast<n2io::LengthType>(list.size()))) {
            return passRefused("dnaMLBehaviorToDNA3", "shaping an ML operation's mesh regions");
        }
        for (std::size_t k = 0; k < list.size(); ++k)
            row[static_cast<std::uint32_t>(k)] = regionPids[list[k].index];
        return true;
    };

    if (isLegacyMode) {
        // Graph "legacy"; ops authored Gather / Network / scatter-group-major
        // in ascending global net order (position within a type == net
        // index), each at its net's owner LOD (a group op at its own).
        n2io::PersistentId graphPid{};
        if (!authorGraph(kRestoredLegacyGraphName, sizeof(kRestoredLegacyGraphName) - 1u, graphPid)) {
            return false;
        }

        auto opPids = impl::makeVec<pma::Vector<n2io::PersistentId>>(alloc);
        opPids.resize(3);
        for (std::uint32_t st = 0; st < 3u; ++st) {
            opPids[st].resize(numNets);
        }
        auto writeRegionsAndDeps = [&](const AuthoredRow& at, std::uint16_t g, std::uint32_t st) -> bool {
            if (!writeRegionRow(at.chunk, at.slot, g, at.lod)) {
                return false;
            }
            if (st > 0u) {
                // Network op n consumes gather op n; the scatter group of n
                // network op n.
                auto deps = fragment.mlOperations(at.chunk).dependencyOperationIds();
                auto row = deps[at.slot];
                if (!row.resize(1)) {
                    return passRefused("dnaMLBehaviorToDNA3", "shaping an ML operation's dependencies");
                }
                row[0] = opPids[st - 1u][g];
            }
            return true;
        };
        for (std::uint32_t st = 0; st < 3u; ++st) {
            for (std::uint16_t g = 0; g < numNets; ++g) {
                if (st == 2u) {
                    auto authored = impl::makeVec<std::uint32_t>(alloc);
                    opPids[st][g] = authorGroupRows(groups[g], graphPid, regionsByGlobalNet[g], authored);
                    if (opPids[st][g] == n2io::PersistentId{}) {
                        return passRefused("dnaMLBehaviorToDNA3", "authoring an ML operation row");
                    }
                    for (const auto row : authored) {
                        if (!writeRegionsAndDeps(authoredRows[row], g, st)) {
                            return false;
                        }
                    }
                    continue;
                }
                const std::uint32_t lod = ownerOf(netActiveLods[g]);
                const std::uint32_t L = placedChunk(lod, regionsByGlobalNet[g]);
                const auto type = st == 0u ? dna3::MLOperationType::Gather : dna3::MLOperationType::Network;
                std::uint32_t slot = 0;
                opPids[st][g] = authorOp(L, graphPid, type, &netActiveLods[g], &slot);
                if (opPids[st][g] == n2io::PersistentId{}) {
                    return passRefused("dnaMLBehaviorToDNA3", "authoring an ML operation row");
                }
                if (st == 0u) {
                    const auto inputs = legacy.getNeuralNetworkInputIndices(g);
                    auto controls = impl::makeVec<n2io::PersistentId>(alloc);
                    controls.reserve(inputs.size());
                    for (std::size_t k = 0; k < inputs.size(); ++k) {
                        controls.push_back(resolveControlPid(inputs[k]));
                    }
                    if (!appendGatherRow(L, opPids[st][g], controls)) {
                        return false;
                    }
                } else {
                    networkRowsByChunk[L].push_back(NetworkRow{
                        opPids[st][g],
                        g,
                        NetworkSpan{static_cast<std::uint16_t>(L), 0u, legacy.getNeuralNetworkLayerCount(g), 0u, 0xFFFFFFFFu}});
                }
                if (!writeRegionsAndDeps(AuthoredRow{L, slot, 0u, lod}, g, st)) {
                    return false;
                }
            }
        }
    } else {
        // Real Ext: graphs authored per T (rank == T), each graph's list in
        // (S, O) order, the ops of one network one after the other. Deps
        // translate ext (set, op) pairs to op PIDs in a second pass.
        const std::uint16_t numMLTypesExt = ext.getMLTypeCount();

        pma::Vector<n2io::PersistentId> graphPids(numMLTypesExt, n2io::PersistentId{}, alloc);
        for (std::uint16_t T = 0; T < numMLTypesExt; ++T) {
            char nameBuf[kRestoredGraphNameCapacity];
            const std::size_t nameLen = restoredGraphName(T, nameBuf);
            if (!authorGraph(nameBuf, nameLen, graphPids[T])) {
                return false;
            }
        }

        // The ops an ext op is stored as: one for an op that is no cut
        // network, the first the op's own.
        auto opPidsExt = impl::makeVec<pma::Vector<pma::Vector<pma::Vector<n2io::PersistentId>>>>(alloc);
        // A legacy network no MLP op names has no op to configure and is
        // dropped under one Loss entry over every such network.
        pma::Vector<std::uint8_t> netNamed(numNets, std::uint8_t{0}, alloc);
        opPidsExt.resize(numMLTypesExt);
        // Every op row authored for the ext op that takes the op's
        // dependency list: a scatter group's, a network's but a piece's
        // behind a body.
        auto rowsExt = impl::makeVec<pma::Vector<pma::Vector<pma::Vector<std::uint32_t>>>>(alloc);
        rowsExt.resize(numMLTypesExt);
        // The width a legacy op hands its consumer, as the legacy file
        // states it: a Gather's parameter count, an MLP's network's last
        // layer's output count, a WeightedSum's first dependency's that
        // names an op; false where none is stated.
        const auto legacyProducedWidth = [&](std::uint16_t T, std::uint16_t S, std::uint16_t O, std::uint32_t& width) -> bool {
            // A chain longer than the type's ops is a cycle.
            std::uint32_t ops = 0;
            for (std::uint16_t set = 0; set < ext.getMLOperationSetCount(T); ++set) {
                ops += ext.getMLOperationCount(T, set);
            }
            for (std::uint32_t hops = 0; hops <= ops; ++hops) {
                const auto type = ext.getMLOperationType(T, S, O);
                const auto params = ext.getMLOperationParameters(T, S, O);
                if (type == dna::MachineLearnedBehaviorOperationType::Gather) {
                    width = static_cast<std::uint32_t>(params.size());
                    return true;
                }
                if (type == dna::MachineLearnedBehaviorOperationType::MLP) {
                    if (params.size() == 0u || params[0] >= numNets) {
                        return false;
                    }
                    const auto net = static_cast<std::uint16_t>(params[0]);
                    const std::uint16_t layers = legacy.getNeuralNetworkLayerCount(net);
                    if (layers == 0u) {
                        return false;
                    }
                    width = static_cast<std::uint32_t>(
                        legacy.getNeuralNetworkLayerBiases(net, static_cast<std::uint16_t>(layers - 1u)).size());
                    return true;
                }
                if (type != dna::MachineLearnedBehaviorOperationType::WeightedSum) {
                    return false;
                }
                const auto depSets = ext.getMLOperationDependencyOperationSetIndices(T, S, O);
                const auto depOps = ext.getMLOperationDependencyOperationIndices(T, S, O);
                bool named = false;
                for (std::size_t d = 0; d < depSets.size() && d < depOps.size() && !named; ++d) {
                    if (countsMLOperation(ext, T, depSets[d], depOps[d])) {
                        S = depSets[d];
                        O = depOps[d];
                        named = true;
                    }
                }
                if (!named) {
                    return false;
                }
            }
            return false;
        };
        // An extension op is grouped only under a network naming no region.
        const auto noRegions = impl::makeVec<NetRegion>(alloc);
        for (std::uint16_t T = 0; T < numMLTypesExt; ++T) {
            opPidsExt[T].resize(ext.getMLOperationSetCount(T));
            rowsExt[T].resize(ext.getMLOperationSetCount(T));
            for (std::uint16_t S = 0; S < ext.getMLOperationSetCount(T); ++S) {
                const std::uint16_t numOps = ext.getMLOperationCount(T, S);
                opPidsExt[T][S].resize(numOps);
                rowsExt[T][S].resize(numOps);
                for (std::uint16_t O = 0; O < numOps; ++O) {
                    if (groupByExtOp[T][S][O] != kNoGroup) {
                        const auto representative = authorGroupRows(groups[static_cast<std::size_t>(groupByExtOp[T][S][O])],
                                                                    graphPids[T],
                                                                    noRegions,
                                                                    rowsExt[T][S][O]);
                        if (representative == n2io::PersistentId{}) {
                            return passRefused("dnaMLBehaviorToDNA3", "authoring an ML operation row");
                        }
                        opPidsExt[T][S][O].push_back(representative);
                        continue;
                    }
                    const auto opType = ext.getMLOperationType(T, S, O);
                    const auto p = ext.getMLOperationParameters(T, S, O);
                    const auto& spans = spansByExtOp[T][S][O];
                    for (std::size_t producerOp = 0; producerOp < spans.size(); ++producerOp) {
                        NetworkSpan span = spans[producerOp];
                        const std::uint32_t spanLOD = span.chunk;
                        const std::uint32_t spanChunk = placedChunk(spanLOD, regionsByGlobalNet[p[0]]);
                        span.chunk = static_cast<std::uint16_t>(spanChunk);
                        std::uint32_t spanSlot = 0;
                        const auto spanPid = authorOp(spanChunk,
                                                      graphPids[T],
                                                      dna3::MLOperationType::Network,
                                                      producerOp == 0u ? &extOpActive[T][S][O] : &unlisted,
                                                      &spanSlot);
                        if (spanPid == n2io::PersistentId{}) {
                            return passRefused("dnaMLBehaviorToDNA3", "authoring an ML operation row");
                        }
                        opPidsExt[T][S][O].push_back(spanPid);
                        networkRowsByChunk[spanChunk].push_back(NetworkRow{spanPid, static_cast<std::uint16_t>(p[0]), span});
                        netNamed[p[0]] = 1u;
                        if (!writeRegionRow(spanChunk, spanSlot, static_cast<std::uint16_t>(p[0]), spanLOD)) {
                            return false;
                        }
                        if (span.firstLayer == 0u) {
                            rowsExt[T][S][O].push_back(static_cast<std::uint32_t>(authoredRows.size()));
                            authoredRows.push_back(AuthoredRow{spanChunk, spanSlot, 0u, spanLOD});
                            continue;
                        }
                        auto bodyRow = fragment.mlOperations(spanChunk).dependencyOperationIds()[spanSlot];
                        if (!bodyRow.resize(1u)) {
                            return passRefused("dnaMLBehaviorToDNA3", "shaping an ML operation's dependencies");
                        }
                        bodyRow[0u] = opPidsExt[T][S][O][0u];
                    }
                    if (!spans.empty()) {
                        continue;
                    }
                    const std::uint32_t L = chunkByExtOp[T][S][O];
                    std::uint32_t slot = 0;
                    const auto pid = authorOp(L, graphPids[T], mlOperationTypeFromExt(opType), &extOpActive[T][S][O], &slot);
                    if (pid == n2io::PersistentId{}) {
                        return passRefused("dnaMLBehaviorToDNA3", "authoring an ML operation row");
                    }
                    opPidsExt[T][S][O].push_back(pid);
                    rowsExt[T][S][O].push_back(static_cast<std::uint32_t>(authoredRows.size()));
                    authoredRows.push_back(AuthoredRow{L, slot, 0u, L});
                    if (opType == dna::MachineLearnedBehaviorOperationType::Gather) {
                        auto controls = impl::makeVec<n2io::PersistentId>(alloc);
                        controls.reserve(p.size());
                        for (std::size_t k = 0; k < p.size(); ++k) {
                            controls.push_back(resolveControlPid(p[k]));
                        }
                        if (!appendGatherRow(L, pid, controls)) {
                            return false;
                        }
                    } else if (opType == dna::MachineLearnedBehaviorOperationType::WeightedSum) {
                        // params[0], the output count (0 without
                        // parameters), is not stored: a count other than the
                        // one the export writes - the width its first
                        // dependency states, 0 where none states one - is one
                        // Loss entry; params[1..] = bit-cast float weights.
                        auto weights = impl::makeVec<float>(alloc);
                        for (std::size_t k = 1; k < p.size(); ++k) {
                            float f;
                            const std::uint32_t bits = static_cast<std::uint32_t>(p[k]);
                            std::memcpy(&f, &bits, sizeof(float));
                            weights.push_back(f);
                        }
                        if (!appendWeightedSumRow(L, pid, weights)) {
                            return false;
                        }
                        const std::uint32_t stated = p.size() != 0u ? static_cast<std::uint32_t>(p[0]) : 0u;
                        std::uint32_t width = 0;
                        const bool derived = legacyProducedWidth(T, S, O, width);
                        char note[256];
                        if (derived && width != stated) {
                            std::snprintf(note,
                                          sizeof(note),
                                          "machineLearnedBehavior/WeightedSum operation (%u, %u, %u): states %u output(s) "
                                          "where its first dependency produces %u; the count is not stored, and the export "
                                          "writes the dependency's width",
                                          static_cast<unsigned>(T),
                                          static_cast<unsigned>(S),
                                          static_cast<unsigned>(O),
                                          static_cast<unsigned>(stated),
                                          static_cast<unsigned>(width));
                            addNote(report, Report::Code::MLWeightedSumOutputsOtherThanWidth, note);
                        } else if (!derived && stated != 0u) {
                            std::snprintf(note,
                                          sizeof(note),
                                          "machineLearnedBehavior/WeightedSum operation (%u, %u, %u): states %u output(s) "
                                          "where no dependency states a width; the count is not stored, and the export "
                                          "writes 0",
                                          static_cast<unsigned>(T),
                                          static_cast<unsigned>(S),
                                          static_cast<unsigned>(O),
                                          static_cast<unsigned>(stated));
                            addNote(report, Report::Code::MLWeightedSumWithoutWidth, note);
                        }
                    }
                    // An MLP naming no network, or one outside the rig's, is
                    // left without a configuration row.
                }
            }
        }
        impl::DroppedIndices unnamedNets;
        for (std::uint16_t g = 0; g < numNets; ++g) {
            if (netNamed[g] == 0u) {
                unnamedNets.add(g);
            }
        }
        if (unnamedNets.numIndices != 0u) {
            char note[224];
            std::snprintf(note,
                          sizeof(note),
                          "neuralNetworks: %zu network(s) %zu..%zu are named by no MLP operation; dropped (DNA3 holds a "
                          "network as its operation's configuration)",
                          unnamedNets.numIndices,
                          unnamedNets.first,
                          unnamedNets.last);
            addNote(report, Report::Code::NeuralNetworksNamedByNoOperation, note);
        }
        // Deps second pass, into each op's (chunk, slot).
        for (std::uint16_t T = 0; T < numMLTypesExt; ++T) {
            for (std::uint16_t S = 0; S < ext.getMLOperationSetCount(T); ++S) {
                for (std::uint16_t O = 0; O < ext.getMLOperationCount(T, S); ++O) {
                    std::size_t numStored = 0;
                    visitStoredMLDependencies(ext, T, S, O, [&numStored](std::uint16_t, std::uint16_t) { ++numStored; });
                    if (numStored == 0u)
                        continue;
                    for (const auto authoredRow : rowsExt[T][S][O]) {
                        const auto& authored = authoredRows[authoredRow];
                        auto deps = fragment.mlOperations(authored.chunk).dependencyOperationIds();
                        auto row = deps[authored.slot];
                        if (!row.resize(static_cast<n2io::LengthType>(numStored))) {
                            return passRefused("dnaMLBehaviorToDNA3", "shaping an ML operation's dependencies");
                        }
                        std::uint32_t stored = 0;
                        visitStoredMLDependencies(ext, T, S, O, [&](std::uint16_t dS, std::uint16_t dO) {
                            n2io::PersistentId pid{};
                            if (dS < opPidsExt[T].size() && dO < opPidsExt[T][dS].size() && !opPidsExt[T][dS][dO].empty()) {
                                // A row reading an op behind the first is a
                                // scatter's, whose one dependency is the cut
                                // network.
                                assert(authored.producerOp < opPidsExt[T][dS][dO].size());
                                pid = opPidsExt[T][dS][dO][authored.producerOp];
                            }
                            row[stored++] = pid;
                        });
                    }
                }
            }
        }
    }

    for (const auto& chunkRows : networkRowsByChunk) {
        for (const auto& row : chunkRows) {
            if (!appendNetworkRow(row.mlOperationId, row.net, row.span)) {
                return false;
            }
        }
    }
    for (const auto& chunkRows : scatterRowsByChunk) {
        for (const auto& row : chunkRows) {
            const GroupOp& op = *row.op;
            const bool appended =
                op.type == dna3::MLOperationType::TransformScatter
                    ? appendTransformScatterRow(row.chunk, row.mlOperationId, op.outputs, op.attributes, op.sources)
                    : appendControlScatterRow(row.chunk, row.mlOperationId, op.outputs, op.sources);
            if (!appended) {
                return false;
            }
        }
    }

    {
        for (std::uint32_t L = 0; L < opChunks.length(); ++L) {
            const auto& chunkRows = opActiveByChunk[L];
            for (std::size_t k = 0; k < chunkRows.size(); ++k) {
                const auto slot = static_cast<n2io::LengthType>(opBase[L] + k);
                const auto pid = cfrag.mlOperations(L).ids()[slot];
                if (!recordListing(fragment,
                                   Format::DNA,
                                   dna3::units::mlOperationIdTable,
                                   L,
                                   numLODs,
                                   pid,
                                   chunkRows[k] != nullptr ? *chunkRows[k] : unlisted)) {
                    return passRefused("dnaMLBehaviorToDNA3", "recording DNA's LOD listing of an ML operation as its LOD set");
                }
            }
        }
    }

    return true;
    N2IO_IGNORE_USELESS_CAST_POP
}

}  // namespace dna3tools
