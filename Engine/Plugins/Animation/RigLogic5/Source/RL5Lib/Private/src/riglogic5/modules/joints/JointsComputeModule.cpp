// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/JointsComputeModule.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledJointsUnit.h"
#include "riglogic5/compiledunits/CompiledMetadataReader.h"
#include "riglogic5/compiledunits/CompiledTables.h"
#include "riglogic5/modules/joints/JointsComputeState.h"
#include "riglogic5/modules/joints/JointsComputeUnit.h"
#include "riglogic5/modules/joints/JointsSource.h"
#include "riglogic5/modules/joints/linear/Layout.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/types/Extent.h"
#include "riglogic5/types/JointAttributes.h"
#include "riglogic5/types/PaddedBlockView.h"
#include "riglogic5/utils/Macros.h"

#include <dna3/LODSets.h>
#include <dna3/Views.h>
#include <n2io/Unit.h>
#include <tdm/Quat.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <new>
#include <type_traits>

namespace rl5 {

namespace {

// One instruction set's kernel factories.
struct KernelFactory {
    linear::Kernels (*linearPrecise)(FloatingPointType, RotationType, tdm::rot_seq, bool);
    quaternion::Kernels (*quaternionPrecise)(FloatingPointType, RotationType, tdm::rot_seq);
    linear::Kernels (*linearFast)(FloatingPointType, RotationType, tdm::rot_seq, bool);
    quaternion::Kernels (*quaternionFast)(FloatingPointType, RotationType, tdm::rot_seq);
};

constexpr InstructionSets<KernelFactory> kKernelFactories{KernelFactory{&linear::kernelsScalarPrecise,
                                                                        &quaternion::kernelsScalarPrecise,
                                                                        &linear::kernelsScalarFast,
                                                                        &quaternion::kernelsScalarFast},
                                                          KernelFactory{&linear::kernelsSSEPrecise,
                                                                        &quaternion::kernelsSSEPrecise,
                                                                        &linear::kernelsSSEFast,
                                                                        &quaternion::kernelsSSEFast},
                                                          KernelFactory{&linear::kernelsAVXPrecise,
                                                                        &quaternion::kernelsAVXPrecise,
                                                                        &linear::kernelsAVXFast,
                                                                        &quaternion::kernelsAVXFast},
                                                          KernelFactory{&linear::kernelsAVX512Precise,
                                                                        &quaternion::kernelsAVX512Precise,
                                                                        &linear::kernelsAVX512Fast,
                                                                        &quaternion::kernelsAVX512Fast},
                                                          KernelFactory{&linear::kernelsNEONPrecise,
                                                                        &quaternion::kernelsNEONPrecise,
                                                                        &linear::kernelsNEONFast,
                                                                        &quaternion::kernelsNEONFast}};

}  // namespace

JointKernels kernelsOf(const ActiveFeatures& features, RotationType rotationType, tdm::rot_seq sequence, bool prefetch) {
    const KernelFactory& entry = kKernelFactories[features.instructionSet];
    JointKernels precise;
    precise.linear = entry.linearPrecise(features.floatingPointType, rotationType, sequence, prefetch);
    precise.quaternion = entry.quaternionPrecise(features.floatingPointType, rotationType, sequence);
    JointKernels fast = precise;
    linear::Kernels fastLinear = entry.linearFast(features.floatingPointType, rotationType, sequence, prefetch);
#if defined(_MSC_VER) && !defined(__clang__)
    // MSVC 19.44 emits a separate broadcast per fused AVX-512 multiply-add and runs the contracted
    // tile 30-45 percent slower than the unfused one (kernel-strategies-research), so that pair takes
    // the Precise tile; the one-lane kernels keep their Fast arm, which is what Stats reports.
    if (features.instructionSet == InstructionSet::AVX512) {
        fastLinear.lanes = nullptr;
    }
#endif
    fast.linear.oneLane = fastLinear.oneLane;
    fast.linear.oneLaneActive = fastLinear.oneLaneActive;
    fast.linear.oneLaneDirect = fastLinear.oneLaneDirect;
    fast.linear.oneLaneActiveDirect = fastLinear.oneLaneActiveDirect;
    fast.linear.convertRotations = fastLinear.convertRotations;
    fast.linear.compose = fastLinear.compose;
    fast.linear.sumPairs = fastLinear.sumPairs;
    if (fastLinear.lanes != nullptr) {
        fast.linear.lanes = fastLinear.lanes;
    }
    const quaternion::Kernels fastQuaternion = entry.quaternionFast(features.floatingPointType, rotationType, sequence);
    fast.quaternion.oneLane = fastQuaternion.oneLane;
    fast.quaternion.compose = fastQuaternion.compose;
    fast.quaternion.lanes = fastQuaternion.lanes;
    return armOf(features, precise, fast);
}

namespace {

JointAttribute quaternionComponent(std::size_t component) {
    return static_cast<JointAttribute>(static_cast<std::uint8_t>(JointAttribute::QuaternionX) + component);
}

JointAttribute eulerComponent(std::size_t component) {
    return static_cast<JointAttribute>(static_cast<std::uint8_t>(JointAttribute::EulerX) + component);
}

// The writes a group declares, in the rig's representation: every row's own attribute, except that a
// quaternion rig declares a converted Euler row as its element of its joint's quad and an Euler rig a Quaternion
// group's joint as its three angles: a Linear group's rows in row order, its added ones first, then each quad's w, then
// each quad's elements no row has (GroupView), the positions the local Jacobian states its outputs at and formGroups
// reads its rows by. One group's at a time.
struct DeclaredWrites {
    explicit DeclaredWrites(MemoryResource* memRes) :
        joints{memRes},
        attributes{memRes} {
    }

    // `order` is the group's rows' source order, its converted rows behind its added ones by rotation, then element; the
    // writes of the group before go.
    void add(const JointGroupSource& source,
             const format::CompiledJointGroup& group,
             const std::uint16_t* order,
             bool quaternionRig) {
        joints.clear();
        attributes.clear();
        if (group.type == JointGroupKind::Linear) {
            std::size_t numAdds = 0ul;
            for (std::uint32_t r = 0u; r < group.rows; ++r) {
                const JointAttribute attribute = source.attributes[order[r]];
                const bool converted = quaternionRig && isEulerFamily(attribute);
                numAdds += converted ? 0ul : 1ul;
                joints.push_back(source.joints[order[r]]);
                attributes.push_back(converted ? quaternionComponent(static_cast<std::size_t>(attribute) -
                                                                     static_cast<std::size_t>(JointAttribute::EulerX))
                                               : attribute);
            }
            addQuadEnds(numAdds);
            return;
        }
        const std::size_t components = quaternionRig ? 4ul : 3ul;
        for (std::size_t j = 0ul; j < source.joints.size(); ++j) {
            for (std::size_t c = 0ul; c < components; ++c) {
                joints.push_back(source.joints[j]);
                attributes.push_back(quaternionRig ? quaternionComponent(c) : eulerComponent(c));
            }
        }
    }

    // Behind a Linear group's rows, its converted ones from `numAdds` on: each rotation's w, then each one's elements
    // no row has. A rotation's rows are consecutive and of one joint, no two of a group's rotations of the same.
    void addQuadEnds(std::size_t numAdds) {
        const std::size_t rows = joints.size();
        for (std::size_t r = numAdds; r < rows; ++r) {
            if ((r == numAdds) || !(joints[r] == joints[r - 1ul])) {
                const PersistentId joint = joints[r];
                joints.push_back(joint);
                attributes.push_back(quaternionComponent(3ul));
            }
        }
        for (std::size_t r = numAdds; r < rows;) {
            std::uint32_t elements = 0u;
            const PersistentId joint = joints[r];
            for (; (r < rows) && (joints[r] == joint); ++r) {
                elements |=
                    1u << (static_cast<std::uint32_t>(attributes[r]) - static_cast<std::uint32_t>(JointAttribute::QuaternionX));
            }
            for (std::size_t e = 0ul; e < 3ul; ++e) {
                if (((elements >> e) & 1u) == 0u) {
                    joints.push_back(joint);
                    attributes.push_back(quaternionComponent(e));
                }
            }
        }
    }

    Vector<PersistentId> joints;
    Vector<JointAttribute> attributes;
};

// A group's kernels are its kind's: `Kind` is the group's, a template argument so the family is chosen once a group,
// never at each call.
template<JointGroupKind Kind>
FORCE_INLINE bool isLinear() {
    return Kind == JointGroupKind::Linear;
}

// An exclusive chunk's lane stores its outputs outright, the first writer's value bit for bit (up to the sign of
// zero); another chunk's lane composes them onto what an earlier co-writer wrote through the group's kernel, inside
// its model region. A tiled lane's added rows the tile stored already, so it lands its converted quads alone.
template<bool Exclusive, JointGroupKind Kind>
FORCE_INLINE void storeLane(const JointsComputeUnit& unit,
                            const JointGroup& group,
                            const float* outputs,
                            float* transforms,
                            Lane lane,
                            Lane stride,
                            bool quadsOnly) {
    const Slot* rowSlots = group.rowSlots;
    const std::uint32_t numAdds = quadsOnly ? 0u : group.numAdds;
    if (!Exclusive) {
        const auto compose = isLinear<Kind>() ? unit.linear.compose : unit.quaternion.compose;
        compose(transforms, outputs, rowSlots, group.view, numAdds, quadsOf<Kind>(group), lane, stride);
        return;
    }
    for (std::uint32_t i = 0u; i < numAdds; ++i) {
        const std::uint32_t row = addedRowOf<Kind>(i);
        transforms[address(rowSlots[row], lane, stride)] = outputs[row];
    }
    for (std::uint32_t i = 0u, quads = quadsOf<Kind>(group); i < quads; ++i) {
        const ScratchSlot quad = quadOf<Kind>(rowSlots, group.view, i);
        const float* written = outputs + quad.scratch;
        float* x = transforms + address(quad.slot, lane, stride);
        x[0] = written[0];
        x[stride] = written[1];
        x[2ul * stride] = written[2];
        x[3ul * stride] = written[3];
    }
}

// Whether a lane of `group` reads gathered inputs: where the instance has several lanes (`Gathers`) or a Linear group
// merges pairs. A call, so that no condition reads as a constant where `Gathers` or the group's `Type` decides it.
template<bool Gathers, JointGroupKind Type>
FORCE_INLINE bool gathersInputs(const JointGroup& group) {
    // MSVC 14.0 counts `group` unreferenced in the instantiations where `Gathers` or `Type` folds the answer.
    RL5_UNUSED(group);
    return Gathers || (isLinear<Type>() && (group.view.numMergedPairs != 0u));
}

// One lane of one group through its one-lane kernel: the inputs gathered where the instance has several
// lanes (`Gathers`) or the group merges pairs (the dense pair read), the kernel into the scratch, the scratch composed
// into the lane's Transform column.
template<bool Exclusive, bool Gathers, JointGroupKind Kind>
FORCE_INLINE void evaluateLane(const JointsComputeUnit& unit,
                               const JointGroup& group,
                               const float* controls,
                               float* transforms,
                               float* inputs,
                               float* outputs,
                               Lane lane,
                               Lane stride) {
    const std::uint16_t* dense = unit.dense.data();
    const std::uint16_t* columnIndices = group.columnSlots;
    const float* in = controls;
    if (gathersInputs<Gathers, Kind>(group)) {
        gatherInputs(unit, group, controls, inputs, lane, stride);
        columnIndices = dense;
        in = inputs;
    }
    const auto oneLane = isLinear<Kind>() ? unit.linear.oneLane : unit.quaternion.oneLane;
    oneLane(group.view, columnIndices, dense, unit.conversion, in, outputs);
    storeLane<Exclusive, Kind>(unit, group, outputs, transforms, lane, stride, false);
}

// The share of a unit's Linear columns up to which a one-lane step walks its groups over their nonzero
// columns alone (the active-columns walk of OneLaneActiveKernel.h) and above which it streams every block: the
// listing costs one read per input slot of the unit and one bit set and taken per nonzero column,
// the walk one indexed load pair per nonzero column per block against the dense walk's streamed line.
// Measured (riglogic5-k9j8, Zen 4, two face rigs, recorded face clips at one lane, Joints step, ceilings
// 5 / 10 / 20 / 35 against the dense walk): a range-of-motion clip (90% zero columns per frame, p10 79%) LOD 0 is
// 22 / 27 / 10 percent faster and 13 percent slower, LOD 3 12 / 6 percent faster and 38 / 80 percent slower; an
// expression clip (97.5% zero) and a control sweep (99%) are 65-77 percent faster at every ceiling; PRNG inputs with
// half the controls zero (the band just under 10 percent) read 15 percent slower than the dense walk at LOD 3 under 10.
// The Cortex-A57 crossover is unmeasured (its PRNG table puts it between 50 and 80 percent zero inputs).
// The measurement applied the ceiling to about a tenth of a LOD's Linear columns at a time. Applied to a whole
// unit, as it is, the frames it moves between the two walks (range-of-motion clips at LODs 0 to 3, scalar and SSE)
// read within the spread of nine runs on the wall clock, one cell 5.7 percent slower.
constexpr std::uint32_t kActiveColumnsCeilingPercent = 5u;

// A group's set bits, those of its `words` words from `bits`, as its columns, ascending, into `columns`, the first
// kActiveListLength of them at most; returns how many. The bound holds whoever wrote the words: a place of carried
// bytes is shared, a head is no proof, and a listing of the unit's own sets kActiveListLength bits at most, so the
// bound cuts none of its own. The lowest set bit's index is read off a de Bruijn sequence, the 64 six-bit windows of
// which are all distinct.
FORCE_INLINE std::uint32_t decodeActiveColumns(const std::uint64_t* bits, std::uint32_t words, std::uint16_t* columns) {
    static constexpr std::uint8_t kBitIndex[64] = {0u,  1u,  48u, 2u,  57u, 49u, 28u, 3u,  61u, 58u, 50u, 42u, 38u, 29u, 17u, 4u,
                                                   62u, 55u, 59u, 36u, 53u, 51u, 43u, 22u, 45u, 39u, 33u, 30u, 24u, 18u, 12u, 5u,
                                                   63u, 47u, 56u, 27u, 60u, 41u, 37u, 16u, 54u, 35u, 52u, 21u, 44u, 32u, 23u, 11u,
                                                   46u, 26u, 40u, 15u, 34u, 20u, 31u, 10u, 25u, 14u, 19u, 9u,  13u, 8u,  7u,  6u};
    constexpr std::uint64_t kDeBruijn = 0x03F79D71B4CB0A89ull;
    // Most groups of a listed frame have no set bit: their words are tested together, before any is walked.
    std::uint64_t any = 0u;
    for (std::uint32_t w = 0u; w < words; ++w) {
        any |= bits[w];
    }
    std::uint32_t decoded = 0u;
    for (std::uint32_t w = 0u; (any != 0u) && (w < words); ++w) {
        for (std::uint64_t word = bits[w]; word != 0u;) {
            if (decoded == kActiveListLength) {
                return decoded;
            }
            const std::uint64_t lowest = word & (~word + 1u);
            columns[decoded++] = static_cast<std::uint16_t>(64u * w + kBitIndex[(lowest * kDeBruijn) >> 58u]);
            word ^= lowest;
        }
    }
    return decoded;
}

// The nonzero columns of every Linear group of the unit listed as the set bits of the unit's `activeWords` words in
// the raw storage at `activeBits`, unless more than the unit's ceiling of its Linear columns is nonzero: false then,
// the storage left as it was. The slots are counted first, largest first, so dense inputs cross the ceiling within a
// few reads and list nothing, each nonzero slot under the ceiling noted on this call's stack at the place of its last
// column in the count; a frame under the ceiling starts each word's lifetime at zero and walks the notes back from the
// count, setting each noted slot's columns: the setting reads no control.
bool listActiveColumns(const JointsComputeUnit& unit, const float* controls, char* activeBits) {
    const Slot* const slots = unit.inputSlots.data();
    const std::uint16_t* const firsts = unit.inputFirsts.data();
    const auto numSlots = static_cast<std::uint32_t>(unit.inputSlots.size());
    std::uint32_t nonzero[kActiveListLength];
    const std::uint32_t ceiling = unit.activeCeiling;
    std::uint32_t listing = 0u;
    // A control's bits under the sign: other than zero where `value != 0.0f`, a subnormal included whatever the
    // floating-point environment makes of it.
    const auto magnitudeBits = [controls, slots](std::uint32_t i) {
        std::uint32_t value;
        std::memcpy(&value, controls + slots[i], sizeof(value));
        return value & 0x7FFFFFFFu;
    };
    const auto note = [&listing, &nonzero, firsts, ceiling](std::uint32_t i) {
        listing += static_cast<std::uint32_t>(firsts[i + 1u] - firsts[i]);
        if (listing > ceiling) {
            return false;
        }
        nonzero[listing - 1u] = i;
        return true;
    };
    // The slots a frame of nonzero controls reads before it crosses the ceiling go one by one; behind them, where
    // a frame under the ceiling reads mostly zeros, four at a time under one test.
    std::uint32_t slot = 0u;
    for (; slot != unit.activeDenseSlots; ++slot) {
        if ((magnitudeBits(slot) != 0u) && !note(slot)) {
            return false;
        }
    }
    for (; (numSlots - slot) >= 4u; slot += 4u) {
        if ((magnitudeBits(slot) | magnitudeBits(slot + 1u) | magnitudeBits(slot + 2u) | magnitudeBits(slot + 3u)) == 0u) {
            continue;
        }
        for (std::uint32_t one = slot; one != slot + 4u; ++one) {
            if ((magnitudeBits(one) != 0u) && !note(one)) {
                return false;
            }
        }
    }
    for (; slot != numSlots; ++slot) {
        if ((magnitudeBits(slot) != 0u) && !note(slot)) {
            return false;
        }
    }
    const std::uint16_t* incidences = unit.incidences.data();
    for (std::uint32_t w = 0u; w < unit.activeWords; ++w) {
        new (activeBits + w * sizeof(std::uint64_t)) std::uint64_t{0u};
    }
    auto* const bits = reinterpret_cast<std::uint64_t*>(activeBits);
    for (std::uint32_t at = listing; at != 0u;) {
        const std::uint16_t* const noted = firsts + nonzero[at - 1u];
        const std::uint16_t* incidence = incidences + noted[0];
        const std::uint16_t* const end = incidences + noted[1];
        at -= static_cast<std::uint32_t>(end - incidence);
        for (; incidence != end; ++incidence) {
            bits[*incidence >> 6u] |= std::uint64_t{1u} << (*incidence & 63u);
        }
    }
    return true;
}

// The tiled vectors of one group over the partitioned lanes: a Quaternion group through the lane kernel, a Linear
// group through the lane tile (its converted rotations lane by lane after it) where the unit tiles, lane by lane
// through the one-lane kernel otherwise.
template<bool Exclusive, bool Gathers, JointGroupKind Kind>
FORCE_INLINE void evaluateTiled(const JointsComputeUnit& unit,
                                const LaneTiling& tiling,
                                const JointGroup& group,
                                Lane panelLanes,
                                JointsComputeState::Group& scratch,
                                const LaneLists& lists,
                                float* laneScratch,
                                const float* controls,
                                float* transforms,
                                Lane stride) {
    const Slot* columnSlots = group.columnSlots;
    const Slot* rowSlots = group.rowSlots;
    float* outputs = scratch.outputs.data();
    if (!isLinear<Kind>() && (unit.quaternion.lanes != nullptr)) {
        unit.quaternion.lanes(group.view,
                              columnSlots,
                              rowSlots,
                              unit.conversion,
                              controls,
                              transforms,
                              stride,
                              lists.tiledLanes(),
                              Exclusive);
        return;
    }
    const std::uint32_t tileRows = tiledRowsOf(unit.linear.lanes != nullptr, group);
    LaneRange range{};
    if (tileRows == 0u) {
        for (RangeWalk walk{lists, tiling, lists.forms}; walk.nextTiled(&range);) {
            for (Lane lane = range.offset; lane < range.offset + range.numLanes; ++lane) {
                if (lists.states[lane] == LaneState::Participating) {
                    evaluateLane<Exclusive, Gathers, Kind>(unit,
                                                           group,
                                                           controls,
                                                           transforms,
                                                           inputsOf(scratch.outputs, group),
                                                           outputs,
                                                           lane,
                                                           stride);
                }
            }
        }
        return;
    }
    const std::uint32_t rotations = group.view.rotations;
    const linear::LaneRows laneRows = laneRowsOf(group);
    unit.linear.lanes(group.view,
                      columnSlots,
                      laneRows,
                      controls,
                      transforms,
                      laneScratch,
                      scratch.columnInputs.data(),
                      linear::panelled(tileRows, group.view.numMergedPairs) ? scratch.panel.data() : nullptr,
                      panelLanes,
                      stride,
                      lists.tiledLanes(),
                      Exclusive,
                      group.view.numMergedPairs);
    if (rotations == 0u) {
        return;
    }
    const std::uint32_t rows = group.view.region.rows.size;
    for (RangeWalk walk{lists, tiling, lists.forms}; walk.nextTiled(&range);) {
        for (Lane lane = range.offset; lane < range.offset + range.numLanes; ++lane) {
            if (lists.states[lane] != LaneState::Participating) {
                continue;
            }
            // The lane's base is added once, not once a gathered row.
            const float* stagedOfLane = Exclusive ? nullptr : laneScratch + lane;
            for (std::uint32_t row = group.numAdds; row < rows; ++row) {
                outputs[row] = Exclusive ? transforms[address(rowSlots[row], lane, stride)]
                                         : stagedOfLane[static_cast<std::size_t>(row - laneRows.firstStaged) * stride];
            }
            unit.linear.convertRotations(group.view, unit.dense.data(), unit.conversion, outputs);
            storeLane<Exclusive, Kind>(unit, group, outputs, transforms, lane, stride, true);
        }
    }
}

// One group of kind `Kind` over the partitioned lanes, every column of it: the tiled vectors (evaluateTiled), then
// every listed lane through the one-lane kernel. The group writes its own scratch alone; a slot table is read where
// a path reads it.
template<bool Exclusive, bool Gathers, JointGroupKind Kind>
FORCE_INLINE void evaluateGroupOf(const JointsComputeUnit& unit,
                                  const LaneTiling& tiling,
                                  const JointGroup& group,
                                  Lane panelLanes,
                                  JointsComputeState::Group& scratch,
                                  const LaneLists& lists,
                                  bool tiled,
                                  float* laneScratch,
                                  const float* controls,
                                  float* transforms,
                                  Lane stride) {
    // A direct store reads the one lane's Control store in place, a merging group its gather: only where no lane
    // gathers.
    if (Exclusive) {
        if (!Gathers) {
            if (lists.listed == 0ul) {
                return;
            }
            const auto oneLaneDirect = isLinear<Kind>() ? unit.linear.oneLaneDirect : unit.quaternion.oneLane;
            if (!isLinear<Kind>() || (group.view.numMergedPairs == 0u)) {
                oneLaneDirect(group.view, group.columnSlots, group.rowSlots, unit.conversion, controls, transforms);
                return;
            }
            float* inputs = inputsOf(scratch.outputs, group);
            gatherInputs(unit, group, controls, inputs, 0u, 1u);
            oneLaneDirect(group.view, unit.dense.data(), group.rowSlots, unit.conversion, inputs, transforms);
            return;
        }
    }
    if (tiled) {
        evaluateTiled<Exclusive, Gathers, Kind>(unit,
                                                tiling,
                                                group,
                                                panelLanes,
                                                scratch,
                                                lists,
                                                laneScratch,
                                                controls,
                                                transforms,
                                                stride);
    }
    float* inputs = inputsOf(scratch.outputs, group);
    float* outputs = scratch.outputs.data();
    for (std::size_t i = 0ul; i < lists.listed; ++i) {
        evaluateLane<Exclusive, Gathers, Kind>(unit, group, controls, transforms, inputs, outputs, lists.laneList[i], stride);
    }
}

// One group over the partitioned lanes through its kind's kernels.
template<bool Exclusive, bool Gathers>
FORCE_INLINE void evaluateGroup(const JointsComputeUnit& unit,
                                const LaneTiling& tiling,
                                const JointGroup& group,
                                Lane panelLanes,
                                JointsComputeState::Group& scratch,
                                const LaneLists& lists,
                                bool tiled,
                                float* laneScratch,
                                const float* controls,
                                float* transforms,
                                Lane stride) {
    if (group.kind == JointGroupKind::Linear) {
        evaluateGroupOf<Exclusive, Gathers, JointGroupKind::Linear>(unit,
                                                                    tiling,
                                                                    group,
                                                                    panelLanes,
                                                                    scratch,
                                                                    lists,
                                                                    tiled,
                                                                    laneScratch,
                                                                    controls,
                                                                    transforms,
                                                                    stride);
    } else {
        evaluateGroupOf<Exclusive, Gathers, JointGroupKind::Quaternion>(unit,
                                                                        tiling,
                                                                        group,
                                                                        panelLanes,
                                                                        scratch,
                                                                        lists,
                                                                        tiled,
                                                                        laneScratch,
                                                                        controls,
                                                                        transforms,
                                                                        stride);
    }
}

// The groups [groupBegin, groupEnd) of a one-lane instance whose Prepare chunk listed its nonzero columns: a
// Linear group walks the columns `activeBits` names, decoded here into a list on this call's stack, a zero
// word yielding none. Out of line: on the stack of evaluateGroups the list put a stack check on the dense walk, 9
// instructions a call (callgrind, gcc-11).
template<bool Exclusive>
RL5_NOINLINE void evaluateGroupsListed(const JointsComputeUnit& unit,
                                       const LaneTiling& tiling,
                                       std::uint32_t groupBegin,
                                       std::uint32_t groupEnd,
                                       Lane panelLanes,
                                       const std::uint64_t* activeBits,
                                       JointsComputeState::Group& scratch,
                                       const LaneLists& lists,
                                       bool tiled,
                                       float* laneScratch,
                                       const float* controls,
                                       float* transforms,
                                       Lane stride) {
    const JointGroup* groups = unit.storage.groups.data();
    std::uint16_t columns[kActiveListLength];
    const auto oneLaneActive = unit.linear.oneLaneActive;
    const auto oneLaneActiveDirect = unit.linear.oneLaneActiveDirect;
    const Lane lane = lists.laneList[0];
    for (std::uint32_t g = groupBegin; g < groupEnd; ++g) {
        const JointGroup& group = groups[g];
        if (group.kind != JointGroupKind::Linear) {
            evaluateGroupOf<Exclusive, false, JointGroupKind::Quaternion>(unit,
                                                                          tiling,
                                                                          group,
                                                                          panelLanes,
                                                                          scratch,
                                                                          lists,
                                                                          tiled,
                                                                          laneScratch,
                                                                          controls,
                                                                          transforms,
                                                                          stride);
            continue;
        }
        const AlignedColumns& walked = group.view.region.columns;
        const std::uint32_t groupColumns = walked.size;
        std::uint32_t numColumns = decodeActiveColumns(activeBits + group.bitsOffset, (groupColumns + 63u) >> 6u, columns);
        while ((numColumns != 0u) && (columns[numColumns - 1u] >= groupColumns)) {
            --numColumns;
        }
        const std::uint16_t* columnIndices = group.columnSlots;
        const float* in = controls;
        if (group.view.numMergedPairs != 0u) {
            // The listed columns' inputs alone, a merged pair's summed: the walk reads no other.
            float* inputs = inputsOf(scratch.outputs, group);
            for (std::uint32_t i = 0u; i < numColumns; ++i) {
                inputs[columns[i]] = controls[group.columnSlots[columns[i]]];
            }
            unit.linear.sumPairs(group, controls, columns, numColumns, inputs, 0u, 1u);
            columnIndices = unit.dense.data();
            in = inputs;
        }
        if (Exclusive) {
            oneLaneActiveDirect(group.view, columnIndices, group.rowSlots, unit.conversion, columns, numColumns, in, transforms);
            continue;
        }
        float* outputs = scratch.outputs.data();
        oneLaneActive(group.view, columnIndices, unit.dense.data(), unit.conversion, columns, numColumns, in, outputs);
        storeLane<Exclusive, JointGroupKind::Linear>(unit, group, outputs, transforms, lane, stride, false);
    }
}

// The groups [groupBegin, groupEnd) of the unit over the lanes the LOD's Prepare chunk partitioned: every column
// of each, or on a one-lane instance whose Prepare chunk listed them (`columnsListed`) a Linear group's listed
// columns alone, `activeBits` the listing's words. A group writes the calling thread's scratch alone and reads what
// the Prepare chunk left. A null `state` (`createState`) tiles no lane and reads no panel or lane scratch.
template<bool Exclusive, bool Gathers>
void evaluateGroups(const JointsComputeUnit& unit,
                    const LaneTiling& tiling,
                    std::uint32_t groupBegin,
                    std::uint32_t groupEnd,
                    bool columnsListed,
                    JointsComputeState* state,
                    const std::uint64_t* activeBits,
                    float* chunkPoolBuffer,
                    const LaneLists& lists,
                    const float* controls,
                    float* transforms,
                    Lane stride) {
    const bool tiled = unit.tiles && lists.tiled();
    const bool oneLaneLengths = (state == nullptr) || (state->lanes == 1u);
    const Lane panelLanes = (state != nullptr) ? state->panelLanes : Lane{0u};
    JointsComputeState::Group scratch =
        groupPoolBufferOf(oneLaneLengths ? unit.oneLaneLengths : unit.severalLanesLengths,
                          (state != nullptr) ? std::size_t{unit.laneScratchRows} * state->tiling.vectorLanes(state->lanes) : 0ul,
                          panelLanes,
                          chunkPoolBuffer);
    float* laneScratch = scratch.laneScratch.data();
    const JointGroup* groups = unit.storage.groups.data();
    // Columns are listed for one lane, read in place or a merging group's gathered: only where no lane gathers, and
    // only where the lane is at the chunk's LOD, so a head an earlier evaluation left stores nothing at a LOD it left.
    const bool walksListed = Gathers ? false : (columnsListed && (lists.listed != 0ul));
    if (walksListed) {
        evaluateGroupsListed<Exclusive>(unit,
                                        tiling,
                                        groupBegin,
                                        groupEnd,
                                        panelLanes,
                                        activeBits,
                                        scratch,
                                        lists,
                                        tiled,
                                        laneScratch,
                                        controls,
                                        transforms,
                                        stride);
        return;
    }
    for (std::uint32_t g = groupBegin; g < groupEnd; ++g) {
        evaluateGroup<Exclusive, Gathers>(unit,
                                          tiling,
                                          groups[g],
                                          panelLanes,
                                          scratch,
                                          lists,
                                          tiled,
                                          laneScratch,
                                          controls,
                                          transforms,
                                          stride);
    }
}

template<bool Exclusive>
void evaluateChunk(const JointsComputeUnit& unit,
                   const LaneTiling& tiling,
                   std::uint32_t groupBegin,
                   std::uint32_t groupEnd,
                   bool columnsListed,
                   JointsComputeState* state,
                   const std::uint64_t* activeBits,
                   float* chunkPoolBuffer,
                   const LaneLists& lists,
                   const float* controls,
                   Lane stride,
                   RigInstance* instance) {
    float* transforms = instance->values(AddressSpace::Transform).data();
    if (stride == 1u) {
        evaluateGroups<Exclusive, false>(unit,
                                         tiling,
                                         groupBegin,
                                         groupEnd,
                                         columnsListed,
                                         state,
                                         activeBits,
                                         chunkPoolBuffer,
                                         lists,
                                         controls,
                                         transforms,
                                         stride);
    } else {
        evaluateGroups<Exclusive, true>(unit,
                                        tiling,
                                        groupBegin,
                                        groupEnd,
                                        false,
                                        state,
                                        activeBits,
                                        chunkPoolBuffer,
                                        lists,
                                        controls,
                                        transforms,
                                        stride);
    }
}

// The head a unit's Prepare chunk at `lod` writes where it `listed`: the unit by its address, then `lod` plus one, or
// zero where it listed nothing.
inline void headOf(const JointsComputeUnit& unit, std::uint32_t lod, bool listed, std::uint64_t* head) {
    head[0] = std::uint64_t{reinterpret_cast<std::uintptr_t>(&unit)};
    head[1] = listed ? (std::uint64_t{lod} + 1u) : 0u;
}

// The Prepare chunk at the LOD of the rig `dispatch` names: the lanes at it partitioned into its lane lists by
// `tiling` and, on one lane that participates, the unit's nonzero columns listed behind the head of `place` (null:
// none) and the head written; at a LOD no lane is at, `place` left as it is. Whether it listed, which tells the group
// chunks which walk they take there. `controls` and `stride` are the instance's Control values and lane stride.
bool prepareChunk(const JointsComputeUnit& unit,
                  const LaneTiling& tiling,
                  const Chunk& dispatch,
                  JointsComputeState* state,
                  char* place,
                  const float* controls,
                  Lane stride,
                  ComputePoolState* pool) {
    const LaneLists& lists =
        partitionLanes(pool->instance(), dispatch.lod, pool->lod(0u), &tiling, (state != nullptr) ? &state->laneLists : nullptr);
    if ((place == nullptr) || (lists.listed == 0ul)) {
        return false;
    }
    const bool listed = (stride == 1u) && listActiveColumns(unit, controls, place + kListingHeadWords * sizeof(std::uint64_t));
    std::uint64_t head[kListingHeadWords];
    headOf(unit, dispatch.lod, listed, head);
    std::memcpy(place, head, sizeof(head));
    return listed;
}

// Whether the head of `place` names `unit` as having listed at `lod`: read as bytes, whoever wrote them.
inline bool listedAt(const JointsComputeUnit& unit, std::uint32_t lod, const char* place) {
    std::uint64_t head[kListingHeadWords];
    std::memcpy(head, place, sizeof(head));
    std::uint64_t own[kListingHeadWords];
    headOf(unit, lod, true, own);
    return (head[0] == own[0]) && (head[1] == own[1]);
}

// The Prepare chunk where the dispatch holds it (`prepares`), then the groups [groupBegin, groupEnd), clamped to the
// unit's, under the tiling of the own LOD the dispatch names: the one body of every dispatch. The listing's words are
// read only behind a head naming this unit, so they are words its own Prepare chunk started.
// Inline: gcc-11 left it out of line, 136 instructions a one-lane whole evaluate of rig46113e at LOD 0 (288,523 ->
// 288,387, callgrind, AVX).
FORCE_INLINE void evaluateChunkRange(const JointsComputeUnit& unit,
                                     ComputePoolState* pool,
                                     JointsComputeState* state,
                                     const Chunk& dispatch,
                                     std::uint32_t groupBegin,
                                     std::uint32_t groupEnd,
                                     bool prepares) {
    RigInstance* instance = pool->instance();
    const LaneTiling& tiling = unit.tilings[dispatch.ownLod];
    // Read once for the Prepare step and the groups alike.
    const RigInstance& view = *instance;
    const float* controls = view.values(AddressSpace::Control).data();
    const Lane stride = instance->laneStride();
    // Handed only to a unit stating carried bytes, which lists.
    char* const place = pool->carried();
    assert((place == nullptr) || !unit.incidences.empty());
    const bool columnsListed = prepares ? prepareChunk(unit, tiling, dispatch, state, place, controls, stride, pool)
                                        : ((place != nullptr) && listedAt(unit, dispatch.lod, place));
    const auto numGroups = static_cast<std::uint32_t>(unit.storage.groups.size());
    const std::uint32_t begin = std::min(groupBegin, numGroups);
    const std::uint32_t end = std::min(groupEnd, numGroups);
    if (begin >= end) {
        return;
    }
    float* const poolBuffer = pool->buffer();
    const LaneLists& lists = listsAt((state != nullptr) ? &state->laneLists : nullptr, dispatch.lod, pool->lod(0u));
    const std::uint64_t* const activeBits =
        columnsListed ? reinterpret_cast<const std::uint64_t*>(place + kListingHeadWords * sizeof(std::uint64_t)) : nullptr;
    if (dispatch.exclusive) {
        evaluateChunk<
            true>(unit, tiling, begin, end, columnsListed, state, activeBits, poolBuffer, lists, controls, stride, instance);
    } else {
        evaluateChunk<
            false>(unit, tiling, begin, end, columnsListed, state, activeBits, poolBuffer, lists, controls, stride, instance);
    }
}

// A group's stored row order, `order[k]` the source row stored k-th: added rows in source order, then the rows `triples`
// names (per rotation the source rows of its x, y and z, kNoRow for none) by rotation, then element.
void orderRows(const JointGroupSource& group, std::uint32_t rotations, const std::uint16_t* triples, std::uint16_t* order) {
    const std::uint32_t rows = group.rows();
    std::uint32_t k = 0u;
    for (std::uint32_t r = 0u; r < rows; ++r) {
        if ((rotations == 0u) || !isEulerFamily(group.attributes[r])) {
            order[k++] = static_cast<std::uint16_t>(r);
        }
    }
    for (std::uint32_t i = 0u; i < 3u * rotations; ++i) {
        if (triples[i] != kNoRow) {
            order[k++] = triples[i];
        }
    }
}

// `dense` 0, 1, 2, ... `widest` long.
void numberDense(std::size_t widest, JointsComputeUnit* target) {
    target->dense.resize(widest);
    for (std::size_t i = 0ul; i < widest; ++i) {
        target->dense[i] = static_cast<std::uint16_t>(i);
    }
}

JointConversion conversionOf(tdm::rot_sign rotationSigns, dna3::RotationMeasure rotationMeasure) {
    const bool radianRig = (rotationMeasure == dna3::RotationMeasure::Radian);
    return JointConversion{rotationSigns,
                           radianRig ? 1.0f : static_cast<float>(tdm::pi() / 180.0),
                           radianRig ? 1.0f : static_cast<float>(180.0 / tdm::pi())};
}

// The unit's storage from its source: one laid group per source group in the kernels' block layout and its
// values in the storage's value type; on a quaternion rig a Linear group's Euler rows gather into the
// rotations the kernel converts, its rows stored in orderRows' order, `sourceRows` the order of every group at
// its rows' place for the writes' declaration. `dense` is as long as the longest scratch or gathered row. The values
// pass from `fragment` through one buffer, a group's at a time.
struct LaidStorage {
    LaidStorage(Result result_, MemoryResource* memRes) :
        result{result_},
        sourceRows{memRes},
        laid{memRes} {
    }

    Result result;
    Vector<std::uint16_t> sourceRows;
    Vector<format::CompiledJointGroup> laid;
};

LaidStorage layOutStorage(const Fragment& fragment,
                          JointsSource* source,
                          const JointKernels& kernels,
                          bool quaternionRig,
                          bool halves,
                          JointsComputeUnit* target,
                          MemoryResource* memRes) {
    LaidStorage laidOut{Status::Ok, memRes};
    JointStorage& storage = target->storage;
    std::size_t widest = 0ul;
    std::size_t rotationsTotal = 0ul;
    UnorderedMap<PersistentId, std::uint32_t> rotationOf{memRes};
    Vector<std::uint16_t> triples{memRes};
    laidOut.laid.reserve(source->groups.size());
    std::size_t rowsTotal = 0ul;
    std::size_t largestGroup = 0ul;
    std::size_t maxNumRows = 0ul;
    std::size_t maxNumColumns = 0ul;
    for (const JointGroupSource& group : source->groups) {
        rowsTotal += group.rows();
        largestGroup = std::max(largestGroup, group.controls.size() * group.rows());
        maxNumRows = std::max<std::size_t>(maxNumRows, group.rows());
        maxNumColumns = std::max(maxNumColumns, group.controls.size());
    }
    laidOut.sourceRows.assign(rowsTotal, std::uint16_t{0u});
    Vector<std::uint32_t> rowsOffsets{memRes};
    rowsOffsets.reserve(source->groups.size());
    std::size_t rowsFirst = 0ul;
    for (const JointGroupSource& group : source->groups) {
        format::CompiledJointGroup stored{};
        stored.type = group.kind;
        const auto columns = static_cast<std::uint32_t>(group.controls.size());
        const std::uint32_t rows = group.rows();
        const bool linearGroup = (group.kind == JointGroupKind::Linear);
        const std::uint32_t blockHeight =
            linearGroup ? linear::blockHeightOf(rows, kernels.linear.blockHeights()) : kernels.quaternion.blockHeight;
        const std::uint32_t halfHeight = halfHeightOf(group.kind, blockHeight, kernels.quaternion);
        // The record's widths (JointTypes): its lengths and the end of the walk's last full block.
        constexpr std::size_t kSizeCeiling = std::numeric_limits<JointTypes::SizeType>::max();
        if ((columns > kSizeCeiling) || (rows > kSizeCeiling) ||
            (PaddedBlockView<std::uint32_t>{rows, paddedRowsOf(rows, halfHeight), blockHeight, halfHeight}
                 .sizePaddedToLastFullBlock > kSizeCeiling)) {
            return LaidStorage{Status::ModuleRefused, memRes};
        }
        stored.blockHeight = static_cast<JointTypes::SizeType>(blockHeight);
        stored.rows = static_cast<JointTypes::SizeType>(rows);
        stored.columns = static_cast<JointTypes::SizeType>(columns);
        rowsOffsets.push_back(static_cast<std::uint32_t>(rowsFirst));
        rowsFirst += rows;
        triples.clear();
        if (linearGroup && quaternionRig) {
            rotationOf.clear();
            for (std::uint32_t r = 0u; r < rows; ++r) {
                const JointAttribute attribute = group.attributes[r];
                if (!isEulerFamily(attribute)) {
                    continue;
                }
                const auto component = static_cast<std::size_t>(attribute) - static_cast<std::size_t>(JointAttribute::EulerX);
                auto found = rotationOf.find(group.joints[r]);
                if (found == rotationOf.end()) {
                    const std::uint32_t rotation = stored.rotations++;
                    found = rotationOf.emplace(group.joints[r], rotation).first;
                    triples.insert(triples.end(), 3ul, kNoRow);
                }
                // Two rows of one angle (dna3algo's DeltaGroupDuplicateRow) are refused for memory safety: one would
                // convert and the other, with no slot of its own (kInvalidSlot), be stored by the direct kernel and the tile
                // past the Transform store.
                std::uint16_t& row = triples[3ul * found->second + component];
                if (row != kNoRow) {
                    return LaidStorage{Status::ModuleRefused, memRes};
                }
                row = static_cast<std::uint16_t>(r);
            }
            rotationsTotal += stored.rotations;
            // The lane scratch rows, at most three per rotation of the unit, index as uint16.
            if (3ul * rotationsTotal > kTableCeiling) {
                return LaidStorage{Status::ModuleRefused, memRes};
            }
            // A group lists its rotations' elements where one lacks any.
            stored.listsElements = (std::count(triples.begin(), triples.end(), kNoRow) != 0) ? 1u : 0u;
            for (std::size_t q = 0ul; (stored.listsElements != 0u) && (q < stored.rotations); ++q) {
                std::uint8_t elements = 0u;
                for (std::size_t e = 0ul; e < 3ul; ++e) {
                    elements = static_cast<std::uint8_t>(elements | ((triples[3ul * q + e] != kNoRow) ? (1u << e) : 0u));
                }
                storage.rotationElements.push_back(elements);
            }
        }
        // The scratch rows index as uint16.
        const std::size_t scratchLength = static_cast<std::size_t>(rows) + 4ul * stored.rotations;
        if (scratchLength > kTableCeiling) {
            return LaidStorage{Status::ModuleRefused, memRes};
        }
        widest = std::max(widest, scratchLength);
        orderRows(group, stored.rotations, triples.data(), laidOut.sourceRows.data() + rowsOffsets.back());
        laidOut.laid.push_back(stored);
    }
    std::size_t tableLength = 1ul;
    while (tableLength < 2ul * maxNumColumns) {
        tableLength <<= 1u;
    }
    Vector<float> rowMajor{largestGroup, 0.0f, memRes};
    RowPermutation permutation{Vector<std::uint8_t>{maxNumRows, std::uint8_t{0u}, memRes},
                               Vector<float>{maxNumColumns, 0.0f, memRes}};
    ColumnPairs pairs{Vector<std::uint32_t>{maxNumColumns, 0u, memRes},
                      Vector<std::uint16_t>{maxNumColumns, std::uint16_t{}, memRes},
                      Vector<std::uint16_t>{maxNumColumns, std::uint16_t{}, memRes},
                      Vector<std::uint16_t>{tableLength, std::uint16_t{}, memRes},
                      Vector<std::uint32_t>{maxNumColumns, 0u, memRes},
                      Vector<float>{maxNumColumns, 0.0f, memRes},
                      0u};
    Vector<PersistentId> readList{memRes};
    readList.reserve(maxNumColumns);
    Vector<ColumnSpan> spans{memRes};
    // The values are allocated once, at their laid length: a group with pairs has its laid order kept (`laidOrders`,
    // after those of the groups with pairs before it) for the read that lays it out.
    Vector<std::uint16_t> laidOrders{memRes};
    std::size_t valuesLength = 0ul;
    for (std::size_t g = 0ul; g < source->groups.size(); ++g) {
        const JointGroupSource& group = source->groups[g];
        format::CompiledJointGroup& stored = laidOut.laid[g];
        stored.mergedPairs = static_cast<JointTypes::SizeType>(group.pairColumns(fragment, source->unit, &pairs));
        if (stored.mergedPairs != 0u) {
            laidOrders.insert(laidOrders.end(), pairs.order.begin(), pairs.order.begin() + stored.columns);
        }
        const std::uint32_t walked = numWalkedColumnsOf(stored);
        widest = std::max<std::size_t>(widest, walked);
        // A group's block starts aligned to its walk's half block, so every aligned kernel load within it stays aligned.
        const std::uint32_t halfHeight = halfHeightOf(group.kind, stored.blockHeight, kernels.quaternion);
        valuesLength = roundUp(valuesLength, static_cast<std::size_t>(halfHeight));
        stored.valuesOffset = static_cast<JointTypes::OffsetType>(valuesLength);
        valuesLength +=
            static_cast<std::size_t>(storedRowsOf(stored.rows, stored.blockHeight, padToOf(group.kind, kernels.quaternion))) *
            walked;
    }
    valuesLength += kernels.linear.slack();
    if (valuesLength > std::numeric_limits<std::uint32_t>::max()) {
        return LaidStorage{Status::ModuleRefused, memRes};
    }
    if (halves) {
        storage.values.resize<std::uint16_t>(valuesLength);
    } else {
        storage.values.resize<float>(valuesLength);
    }
    std::size_t laidOffset = 0ul;
    for (std::size_t g = 0ul; g < source->groups.size(); ++g) {
        const JointGroupSource& group = source->groups[g];
        const format::CompiledJointGroup& stored = laidOut.laid[g];
        const ArrayView<float> read{rowMajor.data(), std::size_t{stored.rows} * stored.columns};
        group.readValues(fragment, source->unit, read, &spans);
        permutation.apply(ConstArrayView<std::uint16_t>{laidOut.sourceRows.data() + rowsOffsets[g], stored.rows}, read);
        const std::uint32_t walked = numWalkedColumnsOf(stored);
        if (stored.mergedPairs != 0u) {
            std::copy_n(laidOrders.begin() + static_cast<std::ptrdiff_t>(laidOffset), stored.columns, pairs.order.begin());
            pairs.numMergedPairs = mergedPairsOf(stored);
            pairs.reduce(read, stored.rows, stored.columns);
            laidOffset += stored.columns;
        }
        void* dest = halves ? static_cast<void*>(storage.values.data<std::uint16_t>() + stored.valuesOffset)
                            : static_cast<void*>(storage.values.data<float>() + stored.valuesOffset);
        const auto layOut = (group.kind == JointGroupKind::Linear) ? kernels.linear.layOut : kernels.quaternion.layOut;
        layOut(ConstArrayView<float>{read.data(), std::size_t{stored.rows} * walked},
               Extent{stored.rows, walked},
               stored.blockHeight,
               dest);
    }
    // A group's columns in the laid order of its pairs; `pairs.partners` the positions' scratch, free once the values are laid.
    std::size_t ordersOffset = 0ul;
    for (std::size_t g = 0ul; g < source->groups.size(); ++g) {
        const format::CompiledJointGroup& stored = laidOut.laid[g];
        if (stored.mergedPairs == 0u) {
            continue;
        }
        source->groups[g].layColumns(ConstArrayView<std::uint16_t>{laidOrders.data() + ordersOffset, stored.columns},
                                     &readList,
                                     ArrayView<std::uint16_t>{pairs.partners.data(), stored.columns});
        ordersOffset += stored.columns;
    }
    fitToLength(&storage.rotationElements, storage.rotationElements.size());
    numberDense(widest, target);
    target->conversion = conversionOf(source->rotationSigns, source->rotationMeasure);
    return laidOut;
}

// One tiling per own LOD below `numLODs`, the end of the span the unit's chunk states, its crowd thresholds the LOD's.
void packTilings(std::uint32_t numLODs, const JointKernels& kernels, Vector<LaneTiling>* tilings) {
    const LaneWidths widths{kernels.linear.vectorWidth, kernels.linear.narrowWidth};
    tilings->reserve(numLODs);
    for (std::uint32_t lod = 0u; lod < numLODs; ++lod) {
        LaneTiling tiling{};
        if ((kernels.linear.lanes != nullptr) || (kernels.quaternion.lanes != nullptr)) {
            const LaneThresholds thresholds{linear::laneCrowdThreshold(widths.tile, lod),
                                            linear::laneCrowdThreshold(widths.tail, lod)};
            tiling = LaneTiling{widths, thresholds};
        }
        tilings->push_back(tiling);
    }
}

// The Prepare chunk and a chunk per group behind it, each serving every LOD of the unit, a group's declaring its
// columns and writes. A group's chunk is sized by its stored values, rows by walked columns, and stores outright where
// the unit writes alone.
Result declareChunks(CompileContext* context,
                     ConstArrayView<format::CompiledJointGroup> laid,
                     const JointsSource& source,
                     ConstArrayView<std::uint16_t> sourceRows,
                     RotationType rotationType,
                     MemoryResource* memRes) {
    Ports* ports = context->ports();
    const bool quaternionRig = (rotationType == RotationType::Quaternions);
    // One group's declared writes at a time.
    DeclaredWrites writes{memRes};
    std::size_t sourceFirst = 0ul;
    ChunkConfig chunkConfig{context->lods()};
    chunkConfig.type = ChunkType::Prepare;
    Result declared = ports->configure(0u, chunkConfig);
    chunkConfig.type = ChunkType::Compute;
    chunkConfig.store = StorePolicy::OverwriteIfExclusive;
    for (std::uint32_t g = 0u; declared && (g < laid.size()); ++g) {
        const format::CompiledJointGroup& stored = laid[g];
        writes.add(source.groups[g], stored, sourceRows.data() + sourceFirst, quaternionRig);
        sourceFirst += stored.rows;
        const std::size_t numWrites = writes.joints.size();
        const std::uint32_t c = 1u + g;
        declared = ports->read(c, AddressSpace::Control, ConstArrayView<PersistentId>{source.groups[g].controls});
        if (declared) {
            declared = ports->write(c,
                                    AddressSpace::Transform,
                                    ConstArrayView<PersistentId>{writes.joints},
                                    ConstArrayView<JointAttribute>{writes.attributes});
        }
        if (declared) {
            chunkConfig.size = std::uint32_t{stored.rows} * numWalkedColumnsOf(stored);
            declared = ports->configure(c, chunkConfig);
        }
        if (!declared) {
            continue;
        }
        // Every (joint, attribute) resolves to one slot; the kernels read a group's lists over its columns and, where it
        // does not own them, its rows.
        const auto reads = ports->readSlots(c, AddressSpace::Control);
        const auto slots = ports->writeSlots(c, AddressSpace::Transform);
        const bool owned = rowsOwned(stored.type, quaternionRig);
        if ((reads.length() != stored.columns) || (slots.length() != numWrites) || (!owned && (numWrites < stored.rows))) {
            return Status::ModuleRefused;
        }
    }
    if (!declared) {
        return declared;
    }
    return Status::Ok;
}

// The walked column read-list position `c` of a group of `walked` walked columns, its last `numMergedPairs` merged,
// feeds: its own, or past the walked ones the pair's it closes.
std::uint32_t walkedColumnOf(std::uint32_t walked, std::uint32_t numMergedPairs, std::uint32_t c) {
    return (c < walked) ? c : c - numMergedPairs;
}

// Per group the offset of its words in a one-lane listing's activeBits, a bit a walked column of the Linear groups in their
// order and zero for a Quaternion group; the words they take together.
struct ActiveWords {
    Vector<std::uint32_t> offsets;
    std::size_t words;
};

ActiveWords activeWordsOf(ConstArrayView<format::CompiledJointGroup> laid, MemoryResource* memRes) {
    ActiveWords active{Vector<std::uint32_t>{laid.size(), 0u, memRes}, 0ul};
    for (std::size_t g = 0ul; g < laid.size(); ++g) {
        if (laid[g].type == JointGroupKind::Linear) {
            active.offsets[g] = static_cast<std::uint32_t>(active.words);
            active.words += (numWalkedColumnsOf(laid[g]) + 63u) / 64u;
        }
    }
    return active;
}

// `slots`, Control slots of the rig, as numbers in the unit's own layout (impl::UnitSlotLayout) over the tables of
// `fragment` and the objects of other fragments `ports`' reservation holds them in; as they are where one lies in
// neither, which no compile's reservation holds.
Vector<Slot> numberOwnSlots(const Ports& ports, FragmentKey fragment, ConstArrayView<Slot> slots, MemoryResource* memRes) {
    Vector<Slot> own{slots.begin(), slots.end(), memRes};
    const CompileFrame* reserved = PortsAccess::frame(ports);
    if (reserved == nullptr) {
        return own;
    }
    impl::CompiledArrays arrays{};
    arrays.arrays[0] = impl::heldArrayOf(slots);
    arrays.arrays[0].slotFields[0] = impl::SlotFieldAt{0u, AddressSpace::Control};
    arrays.arrays[0].numSlotFields = 1u;
    arrays.length = 1u;
    impl::UnitSlotLayout layout{memRes};
    if (!layout.collect(arrays, *reserved, fragment)) {
        return own;
    }
    for (std::size_t i = 0ul; i < slots.size(); ++i) {
        const Slot numbered = layout.unitSlotOf(AddressSpace::Control, slots[i]);
        if (numbered == kInvalidSlot) {
            return Vector<Slot>{slots.begin(), slots.end(), memRes};
        }
        own[i] = numbered;
    }
    return own;
}

// The own numbers of the `ascending` distinct Control slots the Linear groups of `laid` read, `lowest` the lowest, off
// `ownColumns`: the read lists' slots in the unit's own numbering, a read at its place in every group's list in turn,
// as a restore reads them in the compiled unit, whose copy it moves into the rig's. They order the slots as numberOwnSlots'
// numbers do: both number a space's tables, then its objects, each in its sorted order, a slot by its place in its table or
// object. `ofValue`, a table over at least the span of the slot values from `lowest` whose entries it overwrites, is the
// index's spent count by slot value: the hand-off allocates no table of its own.
Vector<Slot> ownNumbersOf(ConstArrayView<format::CompiledJointGroup> laid,
                          const Vector<SlotList>& columnSlots,
                          ConstArrayView<Slot> ownColumns,
                          const Vector<Slot>& ascending,
                          Slot lowest,
                          Vector<std::uint32_t> ofValue,
                          MemoryResource* memRes) {
    std::size_t read = 0ul;
    for (std::size_t g = 0ul; g < laid.size(); ++g) {
        for (std::uint32_t c = 0u; c < laid[g].columns; ++c, ++read) {
            if (laid[g].type == JointGroupKind::Linear) {
                ofValue[static_cast<std::size_t>(columnSlots[g][c] - lowest)] = ownColumns[read];
            }
        }
    }
    Vector<Slot> own{ascending.size(), Slot{}, memRes};
    for (std::size_t i = 0ul; i < ascending.size(); ++i) {
        own[i] = static_cast<Slot>(ofValue[static_cast<std::size_t>(ascending[i] - lowest)]);
    }
    return own;
}

// The unit's input slots and their column incidences: a counting sort over the slot values its Linear groups read,
// the lowest to the highest, gives every (slot, group, column) of them by slot, then group, then column; the slots
// are then ordered by descending number of columns, slots of an equal number by the unit's own numbers of them (the
// read lists' a restore hands in `ownColumns`, every group's in turn; collected by numberOwnSlots where it hands none),
// so that the list is alike in every rig that reserves the unit's tables and objects at their lengths, each with the
// offset of its incidences, into `listed`, the Prepare chunk's read list. The order selects which slots the Prepare
// chunk lists densely; the columns active, and so every value, do not depend on it. The groups' read lists are read as
// declared, so nothing is declared while this runs. A column's bit is 64 times its group's words offset
// (activeWordsOf) plus its walked column (walkedColumnOf).
void indexInputSlots(ConstArrayView<format::CompiledJointGroup> laid,
                     const Ports& ports,
                     FragmentKey fragment,
                     ConstArrayView<Slot> ownColumns,
                     JointsComputeUnit* target,
                     Vector<Slot>* listed) {
    Vector<SlotList> columnSlots{laid.size(), SlotList{}, target->memRes};
    for (std::uint32_t g = 0u; g < laid.size(); ++g) {
        columnSlots[g] = ports.readSlots(1u + g, AddressSpace::Control);
    }
    const ActiveWords active = activeWordsOf(laid, target->memRes);
    const Vector<std::uint32_t>& wordsOffsets = active.offsets;
    const std::size_t activeWords = active.words;
    Slot lowest = std::numeric_limits<Slot>::max();
    Slot highest = 0u;
    std::size_t linearColumns = 0ul;
    for (std::size_t g = 0ul; g < laid.size(); ++g) {
        const format::CompiledJointGroup& stored = laid[g];
        if (stored.type != JointGroupKind::Linear) {
            continue;
        }
        linearColumns += stored.columns;
        for (std::uint32_t c = 0u; c < stored.columns; ++c) {
            const Slot slot = columnSlots[g][c];
            lowest = std::min(lowest, slot);
            highest = std::max(highest, slot);
        }
    }
    listed->clear();
    target->inputFirsts.clear();
    target->incidences.clear();
    target->activeWords = 0u;
    target->activeCeiling = 0u;
    target->activeDenseSlots = 0u;
    // A column's bit and an input slot's first incidence index as uint16: a unit past either lists nothing and streams
    // every block, as one without a Linear column does.
    if ((linearColumns == 0ul) || (linearColumns > kTableCeiling) || ((64ul * activeWords) > (kTableCeiling + 1ul))) {
        return;
    }
    target->activeWords = static_cast<std::uint32_t>(activeWords);
    const std::size_t slotValues = static_cast<std::size_t>(highest - lowest) + 1ul;
    Vector<std::uint32_t> perSlotValue{slotValues + 1ul, 0u, target->memRes};
    for (std::size_t g = 0ul; g < laid.size(); ++g) {
        const format::CompiledJointGroup& stored = laid[g];
        if (stored.type != JointGroupKind::Linear) {
            continue;
        }
        for (std::uint32_t c = 0u; c < stored.columns; ++c) {
            ++perSlotValue[static_cast<std::size_t>(columnSlots[g][c] - lowest) + 1ul];
        }
    }
    // perSlotValue[v] becomes the first incidence of slot value lowest + v; perSlotValue[slotValues] the total.
    Vector<Slot> ascending{target->memRes};
    Vector<std::uint32_t> firstIncidence{target->memRes};
    for (std::size_t v = 0ul; v < slotValues; ++v) {
        if (perSlotValue[v + 1ul] != 0u) {
            ascending.push_back(static_cast<Slot>(lowest + v));
            firstIncidence.push_back(perSlotValue[v]);
        }
        perSlotValue[v + 1ul] += perSlotValue[v];
    }
    firstIncidence.push_back(perSlotValue[slotValues]);
    // Each of the placements below writes every entry of its table once, ahead of any read of it. No vector load reads
    // these tables: they keep Vector's alignment.
    DefaultInitVector<std::uint16_t, PolyAllocator<std::uint16_t>> bySlot{target->memRes};
    bySlot.resize(perSlotValue[slotValues]);
    for (std::size_t g = 0ul; g < laid.size(); ++g) {
        const format::CompiledJointGroup& stored = laid[g];
        if (stored.type != JointGroupKind::Linear) {
            continue;
        }
        const std::uint32_t walked = numWalkedColumnsOf(stored);
        const std::uint32_t merged = mergedPairsOf(stored);
        for (std::uint32_t c = 0u; c < stored.columns; ++c) {
            const auto fromLowest = static_cast<std::size_t>(columnSlots[g][c] - lowest);
            bySlot[perSlotValue[fromLowest]++] =
                static_cast<std::uint16_t>(64u * wordsOffsets[g] + walkedColumnOf(walked, merged, c));
        }
    }
    const std::size_t numSlots = ascending.size();
    std::size_t reads = 0ul;
    for (const format::CompiledJointGroup& stored : laid) {
        reads += stored.columns;
    }
    // Slots by descending columns, an equal number by ascending own number: two stable counting placements, by own
    // number, then by columns. Each placement's inputs end with it, ahead of the unit's lists the loop below reserves.
    const auto columnsOf = [&firstIncidence](std::size_t i) { return firstIncidence[i + 1ul] - firstIncidence[i]; };
    // Each count becomes the place of the first slot it counted.
    const auto placesOf = [](Vector<std::uint32_t>* counts) {
        std::uint32_t place = 0u;
        for (std::uint32_t& count : *counts) {
            const std::uint32_t these = count;
            count = place;
            place += these;
        }
    };
    DefaultInitVector<std::uint32_t, PolyAllocator<std::uint32_t>> largestFirst{target->memRes};
    largestFirst.resize(numSlots);
    {
        DefaultInitVector<std::uint32_t, PolyAllocator<std::uint32_t>> ownFirst{target->memRes};
        ownFirst.resize(numSlots);
        {
            const Vector<Slot> own =
                ((ownColumns.size() != 0ul) && (ownColumns.size() == reads))
                    ? ownNumbersOf(laid, columnSlots, ownColumns, ascending, lowest, std::move(perSlotValue), target->memRes)
                    : numberOwnSlots(ports, fragment, ConstArrayView<Slot>{ascending.data(), ascending.size()}, target->memRes);
            Slot highestOwn = 0u;
            for (std::size_t i = 0ul; i < numSlots; ++i) {
                highestOwn = std::max(highestOwn, own[i]);
            }
            Vector<std::uint32_t> byOwn{std::size_t{highestOwn} + 1ul, 0u, target->memRes};
            for (std::size_t i = 0ul; i < numSlots; ++i) {
                ++byOwn[own[i]];
            }
            placesOf(&byOwn);
            for (std::size_t i = 0ul; i < numSlots; ++i) {
                ownFirst[byOwn[own[i]]++] = static_cast<std::uint32_t>(i);
            }
        }
        std::uint32_t maxNumColumns = 0u;
        for (std::size_t i = 0ul; i < numSlots; ++i) {
            maxNumColumns = std::max(maxNumColumns, columnsOf(i));
        }
        Vector<std::uint32_t> byColumns{std::size_t{maxNumColumns} + 1ul, 0u, target->memRes};
        for (std::size_t i = 0ul; i < numSlots; ++i) {
            ++byColumns[maxNumColumns - columnsOf(i)];
        }
        placesOf(&byColumns);
        for (const std::uint32_t i : ownFirst) {
            largestFirst[byColumns[maxNumColumns - columnsOf(i)]++] = i;
        }
    }
    listed->reserve(numSlots);
    target->inputFirsts.reserve(numSlots + 1ul);
    target->incidences.reserve(bySlot.size());
    for (std::size_t i = 0ul; i < numSlots; ++i) {
        const std::uint32_t slot = largestFirst[i];
        listed->push_back(ascending[slot]);
        target->inputFirsts.push_back(static_cast<std::uint16_t>(target->incidences.size()));
        target->incidences.insert(target->incidences.end(),
                                  bySlot.begin() + static_cast<std::ptrdiff_t>(firstIncidence[slot]),
                                  bySlot.begin() + static_cast<std::ptrdiff_t>(firstIncidence[slot + 1ul]));
    }
    target->inputFirsts.push_back(static_cast<std::uint16_t>(target->incidences.size()));
    const std::size_t ceiling =
        std::min(target->incidences.size() * kActiveColumnsCeilingPercent / 100u, std::size_t{kActiveListLength});
    std::size_t denseSlots = 0ul;
    for (std::size_t columns = 0ul; (denseSlots < numSlots) && (columns <= ceiling); ++denseSlots) {
        columns += static_cast<std::size_t>(target->inputFirsts[denseSlots + 1ul] - target->inputFirsts[denseSlots]);
    }
    // A slot holds a column at least: neither passes the list length by more than one.
    target->activeCeiling = static_cast<std::uint16_t>(ceiling);
    target->activeDenseSlots = static_cast<std::uint16_t>(denseSlots);
}

// A Linear group's added rows: its rows less the converted ones, its elements at `elements` where it lists them.
std::uint32_t addedRowsOf(const format::CompiledJointGroup& record, const std::uint8_t* elements) {
    GroupView view{};
    view.rotations = record.rotations;
    view.rotationElements = (record.listsElements != 0u) ? elements : nullptr;
    return record.rows - convertedRowsOf(view);
}

// The slots of a list its unit keeps a table of where its ports keep none: none for a list with a table.
std::size_t untabled(const SlotList& list) {
    return (list.table() == nullptr) ? list.length() : 0ul;
}

// The list's table, or, for a span, `owned` with the span's slots written into it.
const Slot* tableIn(const SlotList& list, Slot* owned) {
    if (list.table() != nullptr) {
        return list.table();
    }
    std::copy(list.begin(), list.end(), owned);
    return owned;
}

// The unit's groups from their laid records, once `ports` is committed, its storage's values and elements, its kernels
// and its active words in place: a group's views into the values (its first one in the value array of the storage type
// `valueType`, the rig's) and its elements, its region, what it composes, its active words offset where the unit
// lists columns, and its lists as the committed ones' tables: its columns its read list's, its rows its write list's or,
// where it owns them (rowsOwned), their slots in JointStorage::rowSlots read off it, a joint's x, y and z, its fourth
// row its x's; the unit's input slots the Prepare chunk's read list's. A list its ports keep as a span has no table:
// its slots are written into JointStorage::rowSlots, so the kernels read one form.
void formGroups(ConstArrayView<format::CompiledJointGroup> laid,
                const Ports& ports,
                bool quaternionRig,
                FloatingPointType valueType,
                JointsComputeUnit* target) {
    JointStorage& storage = target->storage;
    const bool halves = (valueType == FloatingPointType::HalfFloat);
    const Vector<std::uint32_t> wordsOffsets = activeWordsOf(laid, target->memRes).offsets;
    const SlotList inputs = ports.readSlots(0u, AddressSpace::Control);
    // Group g's read list at 2g and its write list at 2g + 1, each asked of the ports once.
    Vector<SlotList> lists{2ul * laid.size(), SlotList{}, target->memRes};
    std::size_t owned = untabled(inputs);
    for (std::uint32_t g = 0u; g < laid.size(); ++g) {
        lists[2ul * g] = ports.readSlots(1u + g, AddressSpace::Control);
        lists[2ul * g + 1ul] = ports.writeSlots(1u + g, AddressSpace::Transform);
        owned += rowsOwned(laid[g].type, quaternionRig) ? laid[g].rows : untabled(lists[2ul * g + 1ul]);
        owned += untabled(lists[2ul * g]);
    }
    storage.rowSlots.assign(owned, kInvalidSlot);
    storage.groups.clear();
    storage.groups.reserve(laid.size());
    std::size_t elementsOffset = 0ul;
    std::size_t ownedFirst = 0ul;
    for (std::uint32_t g = 0u; g < laid.size(); ++g) {
        const format::CompiledJointGroup& stored = laid[g];
        JointGroup group{};
        group.kind = stored.type;
        group.view.values = halves ? static_cast<const void*>(storage.values.data<std::uint16_t>() + stored.valuesOffset)
                                   : static_cast<const void*>(storage.values.data<float>() + stored.valuesOffset);
        group.view.rotationElements = (stored.listsElements != 0u) ? storage.rotationElements.data() + elementsOffset : nullptr;
        group.view.blockHeight = static_cast<std::uint8_t>(stored.blockHeight);
        group.view.region = regionOf(stored.rows,
                                     numWalkedColumnsOf(stored),
                                     stored.blockHeight,
                                     halfHeightOf(stored.type, stored.blockHeight, target->quaternion));
        group.view.rotations = stored.rotations;
        group.view.numMergedPairs = static_cast<std::uint8_t>(mergedPairsOf(stored));
        group.numPairs = static_cast<std::uint8_t>(stored.mergedPairs);
        group.bitsOffset = (target->activeWords != 0u) ? static_cast<JointTypes::IndexType>(wordsOffsets[g]) : 0u;
        const SlotList& columns = lists[2ul * g];
        group.columnSlots = tableIn(columns, storage.rowSlots.data() + ownedFirst);
        ownedFirst += untabled(columns);
        const SlotList& writes = lists[2ul * g + 1ul];
        if (stored.type == JointGroupKind::Linear) {
            group.numAdds = static_cast<JointTypes::SizeType>(stored.rows - convertedRowsOf(group.view));
            group.rowSlots = tableIn(writes, storage.rowSlots.data() + ownedFirst);
            ownedFirst += untabled(writes);
            // A Linear group's rows lead its write list, write r row r's, then a w and the absent elements a rotation
            // (DeclaredWrites), each a component of the quad Ports resolves to the joint's base plus the layout's
            // consecutive rotation offsets: quadSlotOf reads the x slot off the w's. A restore refuses a record that
            // breaks it.
            assert(writes.length() == std::size_t{group.numAdds} + 4ul * stored.rotations);
            RotationPlaces places{group.view};
            for (std::uint32_t q = 0u; q < stored.rotations; ++q) {
                std::uint32_t at[4];
                places.next(q, elementsOf(group.view, q), at);
                for (std::uint32_t e = 0u; e < 3u; ++e) {
                    assert(std::uint32_t{group.rowSlots[at[e]]} + 3u == std::uint32_t{group.rowSlots[at[3]]} + e);
                    RL5_UNUSED(e);
                }
                RL5_UNUSED(at);
            }
            elementsOffset += (stored.listsElements != 0u) ? stored.rotations : 0u;
        } else if (quaternionRig) {
            group.numQuads = static_cast<JointTypes::SizeType>(stored.rows / 4u);
            group.rowSlots = tableIn(writes, storage.rowSlots.data() + ownedFirst);
            ownedFirst += untabled(writes);
            // A quad declares one joint's four quaternion components, which Ports resolves to the joint's base plus the
            // layout's consecutive rotation offsets: quadOf reads the x slot and the three after it.
            for (std::uint32_t q = 0u; q < stored.rows / 4u; ++q) {
                const Slot* quad = group.rowSlots + 4u * q;
                RL5_UNUSED(quad);
                assert((quad[1] == quad[0] + 1) && (quad[2] == quad[0] + 2) && (quad[3] == quad[0] + 3));
            }
        } else {
            group.numAdds = static_cast<JointTypes::SizeType>(3u * (stored.rows / 4u));
            Slot* ownRows = storage.rowSlots.data() + ownedFirst;
            assert(writes.length() == group.numAdds);
            for (std::uint32_t row = 0u; row < stored.rows; ++row) {
                ownRows[row] = writes[3u * (row / 4u) + (((row & 3u) == 3u) ? 0u : (row & 3u))];
            }
            group.rowSlots = ownRows;
            ownedFirst += stored.rows;
        }
        storage.groups.push_back(group);
    }
    target->inputSlots = ConstArrayView<Slot>{tableIn(inputs, storage.rowSlots.data() + ownedFirst), inputs.length()};
    assert(ownedFirst + untabled(inputs) == storage.rowSlots.size());
}

// Whether the unit holds a group the tile or the lane kernel runs.
void measureTiles(JointsComputeUnit* target) {
    for (const JointGroup& group : target->storage.groups) {
        if (((group.kind == JointGroupKind::Quaternion) && (target->quaternion.lanes != nullptr)) ||
            (tiledRowsOf(target->linear.lanes != nullptr, group) != 0u)) {
            target->tiles = true;
        }
    }
}

// The unit's groups declared through the context's ports: the Prepare chunk's read list, what it lists the nonzero
// columns by (the Control slots the Linear groups read, each once), the commit, then the groups formed and the pool
// buffer they need measured.
Result commitGroups(ConstArrayView<format::CompiledJointGroup> laid,
                    ConstArrayView<Slot> ownColumns,
                    bool quaternionRig,
                    FloatingPointType valueType,
                    CompileContext* context,
                    JointsComputeUnit* target) {
    Ports* ports = context->ports();
    const Fragment& fragment = context->fragment();
    Vector<Slot> listedSlots{target->memRes};
    indexInputSlots(laid, *ports, FragmentKey{fragment.assetId(), fragment.fragmentId()}, ownColumns, target, &listedSlots);
    const Result listed = ports->read(0u, AddressSpace::Control, ConstArrayView<Slot>{listedSlots});
    if (!listed) {
        return listed;
    }
    const Result committed = ports->commit();
    if (!committed) {
        return committed;
    }
    formGroups(laid, *ports, quaternionRig, valueType, target);
    measureTiles(target);
    measurePoolBuffer(target);
    return Status::Ok;
}

// A laid record's own fields against the kernels: its type, its elements flag (a group converting rotations alone lists
// them), its lengths and its block height a Quaternion group's the kernels', a Linear group's one of the heights the
// kernels walk, the one the compile of a set laying the walked heights up to it selects (another layout's:
// `validate`), so the walk reads the group's last block no further than the slack the restored storage ends with
// (linear::Kernels::slack) bounds.
bool recordBounded(const format::CompiledJointGroup& stored, const JointKernels& kernels, bool quaternionRig) {
    const bool linearGroup = (stored.type == JointGroupKind::Linear);
    if ((!linearGroup && (stored.type != JointGroupKind::Quaternion)) || (stored.listsElements > 1u) ||
        ((stored.listsElements != 0u) && (stored.rotations == 0u)) || (stored.rows == 0u) || (stored.columns == 0u) ||
        (2u * std::uint32_t{stored.mergedPairs} > stored.columns) || (stored.mergedPairs > kMaxMergedPairs) ||
        (!linearGroup && (stored.mergedPairs != 0u)) || (std::size_t{stored.rows} + 4ul * stored.rotations > kTableCeiling) ||
        ((stored.rotations != 0u) && !(linearGroup && quaternionRig)) || (!linearGroup && ((stored.rows % 4u) != 0u))) {
        return false;
    }
    const ConstArrayView<std::uint32_t> heights = kernels.linear.walkedHeights();
    const std::size_t walked =
        static_cast<std::size_t>(std::find(heights.begin(), heights.end(), std::uint32_t{stored.blockHeight}) - heights.begin());
    const std::uint32_t blockHeight =
        linearGroup
            ? ((walked != heights.size())
                   ? linear::blockHeightOf(stored.rows,
                                           ConstArrayView<std::uint32_t>{heights.data() + walked, heights.size() - walked})
                   : 0u)
            : kernels.quaternion.blockHeight;
    if ((blockHeight == 0u) || (stored.blockHeight != blockHeight)) {
        return false;
    }
    const std::uint32_t halfHeight = halfHeightOf(stored.type, blockHeight, kernels.quaternion);
    return (halfHeight != 0u) &&
           (PaddedBlockView<std::uint32_t>{stored.rows, paddedRowsOf(stored.rows, halfHeight), blockHeight, halfHeight}
                .sizePaddedToLastFullBlock <= std::numeric_limits<JointTypes::SizeType>::max());
}

// A Linear group's listed elements: each rotation one to seven (an element at least), one of them short of seven (a
// group of whole rotations lists none), their rows no more than the group's.
bool elementsBounded(const format::CompiledJointGroup& stored, const std::uint8_t* elements) {
    std::uint32_t converted = 0u;
    bool partial = false;
    for (std::size_t q = 0ul; q < stored.rotations; ++q) {
        const std::uint32_t present = elements[q];
        if ((present == 0u) || (present > kEveryElement)) {
            return false;
        }
        partial = partial || (present != kEveryElement);
        converted += rowsOf(present);
    }
    return partial && (converted <= stored.rows);
}

// The writes a group declares: a Linear group's added rows and four a quad, a quaternion rig's Quaternion group's
// rows, an Euler rig's three a joint.
std::size_t writesOf(const format::CompiledJointGroup& stored, std::uint32_t numAdds, bool quaternionRig) {
    if (stored.type == JointGroupKind::Linear) {
        return std::size_t{numAdds} + 4ul * stored.rotations;
    }
    return quaternionRig ? std::size_t{stored.rows} : 3ul * (stored.rows / 4u);
}

// Whether each quad of a group, at `slots` its write list, is four consecutive slots, x first: a Linear group's present
// elements at its converted rows from `numAdds` on, its w at its rows' end + q, its absent elements behind every w, as
// DeclaredWrites lays them; a quaternion rig's Quaternion group's four rows a joint.
bool quadsBounded(const format::CompiledJointGroup& stored,
                  const std::uint8_t* elements,
                  std::uint32_t numAdds,
                  bool quaternionRig,
                  const Slot* slots) {
    if (stored.type != JointGroupKind::Linear) {
        const std::size_t quads = quaternionRig ? std::size_t{stored.rows / 4u} : 0ul;
        for (std::size_t q = 0ul; q < quads; ++q) {
            const Slot* quad = slots + 4ul * q;
            for (std::uint32_t c = 1u; c < 4u; ++c) {
                if (std::uint32_t{quad[c]} != std::uint32_t{quad[0]} + c) {
                    return false;
                }
            }
        }
        return true;
    }
    std::size_t present = numAdds;
    std::size_t absent = std::size_t{stored.rows} + stored.rotations;
    for (std::size_t q = 0ul; q < stored.rotations; ++q) {
        const std::uint32_t listed = (stored.listsElements != 0u) ? std::uint32_t{elements[q]} : std::uint32_t{kEveryElement};
        const std::uint32_t w = slots[std::size_t{stored.rows} + q];
        for (std::uint32_t e = 0u; e < 3u; ++e) {
            const std::size_t at = (((listed >> e) & 1u) != 0u) ? present++ : absent++;
            if (std::uint32_t{slots[at]} + 3u != w + e) {
                return false;
            }
        }
    }
    return true;
}

}  // namespace

bool bounded(ConstArrayView<format::CompiledJointGroup> laid,
             ConstArrayView<std::uint8_t> rotationElements,
             ConstArrayView<Slot> columnSlots,
             ConstArrayView<Slot> writeSlots,
             std::size_t valuesLength,
             const JointKernels& kernels,
             bool quaternionRig) {
    if ((laid.size() == 0ul) || (laid.size() >= std::numeric_limits<std::uint32_t>::max())) {
        return false;
    }
    std::uint64_t valuesEnd = 0u;
    std::size_t rotationsTotal = 0ul;
    std::size_t elementsOffset = 0ul;
    std::size_t columnsOffset = 0ul;
    std::size_t writesOffset = 0ul;
    for (const format::CompiledJointGroup& stored : laid) {
        // The lane scratch rows, at most three per rotation of the unit, index as uint16.
        rotationsTotal += stored.rotations;
        const std::size_t listed = (stored.listsElements != 0u) ? std::size_t{stored.rotations} : 0ul;
        if (!recordBounded(stored, kernels, quaternionRig) || (3ul * rotationsTotal > kTableCeiling) ||
            (rotationElements.size() - elementsOffset < listed)) {
            return false;
        }
        const std::uint8_t* elements = rotationElements.data() + elementsOffset;
        const bool linearGroup = (stored.type == JointGroupKind::Linear);
        if ((listed != 0u) && !elementsBounded(stored, elements)) {
            return false;
        }
        std::uint32_t numAdds = 0u;
        if (linearGroup) {
            numAdds = stored.rows;
            for (std::size_t q = 0ul; q < stored.rotations; ++q) {
                const std::uint32_t present = (listed != 0u) ? std::uint32_t{elements[q]} : std::uint32_t{kEveryElement};
                const std::uint32_t rows = rowsOf(present);
                if (numAdds < rows) {
                    return false;
                }
                numAdds -= rows;
            }
        }
        const std::uint64_t halfHeight = halfHeightOf(stored.type, stored.blockHeight, kernels.quaternion);
        const std::uint64_t offset = ((valuesEnd + halfHeight - 1u) / halfHeight) * halfHeight;
        const std::size_t writes = writesOf(stored, numAdds, quaternionRig);
        if ((stored.valuesOffset != offset) || (columnSlots.size() - columnsOffset < stored.columns) ||
            (writeSlots.size() - writesOffset < writes)) {
            return false;
        }
        valuesEnd =
            offset + std::uint64_t{storedRowsOf(stored.rows, stored.blockHeight, padToOf(stored.type, kernels.quaternion))} *
                         std::uint64_t{numWalkedColumnsOf(stored)};
        const Slot* slots = writeSlots.data() + writesOffset;
        if (!quadsBounded(stored, elements, numAdds, quaternionRig, slots)) {
            return false;
        }
        elementsOffset += listed;
        columnsOffset += stored.columns;
        writesOffset += writes;
    }
    return (valuesEnd == valuesLength) && (elementsOffset == rotationElements.size()) && (columnsOffset == columnSlots.size()) &&
           (writesOffset == writeSlots.size());
}

JointsComputeModule::JointsComputeModule(const Configuration& config_) :
    config{config_},
    features{featuresOf(config_.cpu)},
    blockLayout{blockLayoutOf(features.instructionSet)} {
}

ComputeUnit* JointsComputeModule::createUnit(MemoryResource* memRes) const {
    return PolyAllocator<JointsComputeUnit>{memRes}.newObject(memRes);
}

void JointsComputeModule::destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const {
    auto* joints = static_cast<JointsComputeUnit*>(unit);
    joints->deltaGroups.release(memRes);
    PolyAllocator<JointsComputeUnit>{memRes}.deleteObject(joints);
}

// Null for one lane no vector fits: its lane lists are constant and it holds no lane scratch.
ComputeState* JointsComputeModule::createState(const ComputeUnit* unit,
                                               Lane numLanes,
                                               std::uint32_t /*unused*/,
                                               MemoryResource* memRes) const {
    const auto& joints = *static_cast<const JointsComputeUnit*>(unit);
    if (ChunkLaneLists::constantFor(numLanes, joints.tilings.empty() ? LaneTiling{} : joints.tilings.front())) {
        return nullptr;
    }
    return PolyAllocator<JointsComputeState>{memRes}.newObject(joints, numLanes, memRes);
}

void JointsComputeModule::destroyState(ComputeState* state, MemoryResource* memRes) const {
    PolyAllocator<JointsComputeState>{memRes}.deleteObject(static_cast<JointsComputeState*>(state));
}

constexpr UnitType kJointsUnitTypes[] = {dna3::units::deltaBlock};

ModuleMetadata JointsComputeModule::metadata() const {
    return ModuleMetadata{ConstArrayView<UnitType>{kJointsUnitTypes, 1ul}, units::compiledJoints, 2u, blockLayout};
}

CompilationStatus JointsComputeModule::validate(const Configuration& stated, const CompiledModuleMetadata& listed) const {
    const impl::BlockLayouts layouts{blockLayoutOf(stated.cpu.instructionSet), walkedBlockLayoutOf(stated.cpu.instructionSet)};
    return impl::compiledModuleStatus(metadata(), impl::ModuleReading{layouts, stated.cpu.floatingPointType, false}, listed);
}

Result JointsComputeModule::compile(CompileContext* context, ComputeUnit* unit) const {
    const Fragment& fragment = context->fragment();
    const n2io::UnitId unitId = context->unitId();
    const ConstArrayView<const ComputeUnit*> published = context->published();
    auto& target = *static_cast<JointsComputeUnit*>(unit);
    MemoryResource* memRes = target.memRes;
    target.unit = unitId;
    const LODRange lods = context->lods();
    const ResidentUnits& resident = CompileContextAccess::units(*context);
    // The chunk stating every declared LOD keeps the delta group table for the others, waiting while it is not loaded.
    const n2io::Unit groups = fragment.unit(dna3::units::deltaGroupIdTable, 0u);
    if (resident.holdsEveryDeclared(unitId) && groups && resident.listedFiner(metadata().unitTypes, unitId)) {
        if (groups.status() != n2io::UnitStatus::Ready) {
            return Status::NotResident;
        }
        readDeltaGroups(fragment, &target.deltaGroups, memRes);
    }
    if (lods.first >= lods.end) {
        return Status::Ok;
    }
    // The schema permits a LOD without a deltaBlocks unit of its own.
    const n2io::Unit behavior = fragment.unit(dna3::units::deltaBlock, unitId);
    if (!behavior) {
        return Status::Ok;
    }
    // The id tables at its own id alone: an object of a coarser one resolves through the rig's slots.
    constexpr UnitType kJointTables[] = {dna3::units::jointIdTable};
    if ((behavior.status() != n2io::UnitStatus::Ready) || !context->loaded(ConstArrayView<UnitType>{kJointTables, 1ul}) ||
        !context->loaded(ConstArrayView<UnitType>{kBehaviorInputTables, std::extent<decltype(kBehaviorInputTables)>::value})) {
        return Status::NotResident;
    }
    Vector<format::CompiledJointGroup> laid{memRes};
    // The source stands until the last reader of its lists has run: the input index is built beside none of them.
    {
        JointsSource source{memRes};
        const Result read = source.read(fragment, published, unitId, config);
        if (!read) {
            return read;
        }
        if (source.groups.empty()) {
            return Status::Ok;
        }
        const JointKernels kernels = kernelsOf(features, config.rotationType, source.rotationSequence, config.cpu.prefetch);
        bool linear = false;
        bool quaternion = false;
        for (const JointGroupSource& group : source.groups) {
            linear = linear || (group.kind == JointGroupKind::Linear);
            quaternion = quaternion || (group.kind == JointGroupKind::Quaternion);
        }
        // A rotation order the build left out has no kernel to convert into.
        if ((linear && (kernels.linear.oneLane == nullptr)) || (quaternion && (kernels.quaternion.oneLane == nullptr))) {
            return Result{Status::RotationSequenceNotSupported, static_cast<std::size_t>(source.rotationSequence)};
        }
        target.linear = kernels.linear;
        target.quaternion = kernels.quaternion;
        target.rotationSequence = source.rotationSequence;
        const bool quaternionRig = (config.rotationType == RotationType::Quaternions);
        const bool halves = (features.floatingPointType == FloatingPointType::HalfFloat);
        LaidStorage laidOut = layOutStorage(fragment, &source, kernels, quaternionRig, halves, &target, memRes);
        if (!laidOut.result) {
            return laidOut.result;
        }
        laid = std::move(laidOut.laid);
        const Vector<std::uint16_t>& sourceRows = laidOut.sourceRows;
        packTilings(lods.end, kernels, &target.tilings);
        target.numLODs = context->metadata().numLODs;
        const Result declared = declareChunks(context,
                                              ConstArrayView<format::CompiledJointGroup>{laid},
                                              source,
                                              ConstArrayView<std::uint16_t>{sourceRows},
                                              config.rotationType,
                                              memRes);
        if (!declared) {
            return declared;
        }
    }
    return commitGroups(ConstArrayView<format::CompiledJointGroup>{laid},
                        ConstArrayView<Slot>{},
                        config.rotationType == RotationType::Quaternions,
                        features.floatingPointType,
                        context,
                        &target);
}

namespace {

using CompiledJointsFields = n2io::Reflect<format::CompiledJointsUnit>;

// The arrays of a compiled Joints unit, by field; the two value fields are one array of the kTrailingArrays a dump
// writes and a restore copies, in field order.
constexpr std::size_t kValuesArray = impl::arrayIndexOf<format::CompiledJointsUnit, CompiledJointsFields::Values>();
constexpr std::size_t kHalfValuesArray = impl::arrayIndexOf<format::CompiledJointsUnit, CompiledJointsFields::HalfValues>();
constexpr std::size_t kGroupsArray = impl::arrayIndexOf<format::CompiledJointsUnit, CompiledJointsFields::Groups>();
constexpr std::size_t kRotationElementsArray =
    impl::arrayIndexOf<format::CompiledJointsUnit, CompiledJointsFields::RotationElements>();
constexpr std::size_t kColumnSlotsArray = impl::arrayIndexOf<format::CompiledJointsUnit, CompiledJointsFields::ColumnSlots>();
constexpr std::size_t kWriteSlotsArray = impl::arrayIndexOf<format::CompiledJointsUnit, CompiledJointsFields::WriteSlots>();
constexpr std::size_t kDeltaGroupIdsArray = impl::arrayIndexOf<format::CompiledJointsUnit, CompiledJointsFields::DeltaGroupIds>();
constexpr std::size_t kDeltaGroupSlotsArray =
    impl::arrayIndexOf<format::CompiledJointsUnit, CompiledJointsFields::DeltaGroupSlots>();
constexpr std::size_t kTrailingArrays = 7u;

// The kTrailingArrays, by field.
constexpr std::size_t kValuesTrailing = 0u;
constexpr std::size_t kGroupsTrailing = 1u;
constexpr std::size_t kRotationElementsTrailing = 2u;
constexpr std::size_t kColumnSlotsTrailing = 3u;
constexpr std::size_t kWriteSlotsTrailing = 4u;
constexpr std::size_t kDeltaGroupIdsTrailing = 5u;
constexpr std::size_t kDeltaGroupSlotsTrailing = 6u;

// A unit's laid groups and its groups' read and write lists back to back, in group order: what its compiled unit holds
// of its groups beside their values and elements.
struct LaidGroups {
    explicit LaidGroups(MemoryResource* memRes) :
        laid{memRes},
        columnSlots{memRes},
        writeSlots{memRes} {
    }

    DefaultInitVector<format::CompiledJointGroup> laid;
    DefaultInitVector<Slot> columnSlots;
    DefaultInitVector<Slot> writeSlots;
};

// Whether the chunks `ports` declares are a unit's of `numGroups` groups over `span`: its Prepare chunk and a chunk per
// group, each over the span the unit's chunk states, which a restore declares again from it.
bool chunksOwn(const Ports& ports, std::size_t numGroups, LODRange span) {
    const std::size_t numChunks = (numGroups == 0ul) ? 0ul : 1ul + numGroups;
    bool own = (ports.chunks() == numChunks);
    for (std::uint32_t c = 0u; own && (c < numChunks); ++c) {
        const LODRange lods = ports.configuration(c).lods;
        own = (lods.first == span.first) && (lods.end == span.end);
    }
    return own;
}

// `unit`'s groups as their compile laid them, each record's first value its view's offset in the value array of the
// storage type `valueType`, the rig's, and their lists as `ports` declares them.
LaidGroups laidGroupsOf(const JointsComputeUnit& unit, const Ports& ports, FloatingPointType valueType) {
    const FloatArray& values = unit.storage.values;
    const bool halves = (valueType == FloatingPointType::HalfFloat);
    LaidGroups groups{unit.memRes};
    for (std::uint32_t g = 0u; g < unit.storage.groups.size(); ++g) {
        const JointGroup& group = unit.storage.groups[g];
        const auto offset =
            halves ? static_cast<std::size_t>(static_cast<const std::uint16_t*>(group.view.values) - values.data<std::uint16_t>())
                   : static_cast<std::size_t>(static_cast<const float*>(group.view.values) - values.data<float>());
        format::CompiledJointGroup record{};
        record.valuesOffset = static_cast<JointTypes::OffsetType>(offset);
        record.rows = group.view.region.rows.size;
        record.columns = static_cast<JointTypes::SizeType>(group.view.region.columns.size + group.view.numMergedPairs);
        record.mergedPairs = group.numPairs;
        record.rotations = group.view.rotations;
        record.blockHeight = group.view.blockHeight;
        record.type = group.kind;
        record.listsElements = (group.view.rotationElements != nullptr) ? 1u : 0u;
        groups.laid.push_back(record);
        const SlotList reads = ports.readSlots(1u + g, AddressSpace::Control);
        const SlotList writes = ports.writeSlots(1u + g, AddressSpace::Transform);
        groups.columnSlots.insert(groups.columnSlots.end(), reads.begin(), reads.end());
        groups.writeSlots.insert(groups.writeSlots.end(), writes.begin(), writes.end());
    }
    return groups;
}

// The end of the last of `laid`'s values, stored by `quaternion`'s block layout.
std::size_t laidValuesLengthOf(ConstArrayView<format::CompiledJointGroup> laid, const quaternion::Kernels& quaternion) {
    if (laid.size() == 0ul) {
        return 0ul;
    }
    const format::CompiledJointGroup& last = laid[laid.size() - 1ul];
    return std::size_t{last.valuesOffset} +
           std::size_t{storedRowsOf(last.rows, last.blockHeight, padToOf(last.type, quaternion))} *
               std::size_t{numWalkedColumnsOf(last)};
}

}  // namespace

Result JointsComputeModule::dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitId unitId) const {
    if (fragment == nullptr) {
        return Status::NullArgument;
    }
    const auto& source = *static_cast<const JointsComputeUnit*>(unit);
    const JointStorage& storage = source.storage;
    const LaidGroups groups = laidGroupsOf(source, ports, features.floatingPointType);
    const std::size_t valuesLength =
        laidValuesLengthOf(ConstArrayView<format::CompiledJointGroup>{groups.laid}, source.quaternion);
    const DeltaGroupUnit* kept = source.deltaGroups.get();
    const impl::CompiledArrays::Held trailing[] = {
        (features.floatingPointType == FloatingPointType::HalfFloat)
            ? impl::heldArrayOf(ConstArrayView<std::uint16_t>{storage.values.data<std::uint16_t>(), valuesLength})
            : impl::heldArrayOf(ConstArrayView<float>{storage.values.data<float>(), valuesLength}),
        impl::heldArrayOf(ConstArrayView<format::CompiledJointGroup>{groups.laid.data(), groups.laid.size()}),
        impl::heldArrayOf(ConstArrayView<std::uint8_t>{storage.rotationElements.data(), storage.rotationElements.size()}),
        impl::heldArrayOf(ConstArrayView<Slot>{groups.columnSlots.data(), groups.columnSlots.size()}),
        impl::heldArrayOf(ConstArrayView<Slot>{groups.writeSlots.data(), groups.writeSlots.size()}),
        impl::heldArrayOf((kept != nullptr) ? ConstArrayView<PersistentId>{kept->ids.data(), kept->ids.size()}
                                            : ConstArrayView<PersistentId>{}),
        impl::heldArrayOf((kept != nullptr) ? ConstArrayView<std::uint32_t>{kept->slots.data(), kept->slots.size()}
                                            : ConstArrayView<std::uint32_t>{})};
    const UnitTables<impl::NoCompiledBlock> tables;
    const bool dumped = chunksOwn(ports, storage.groups.size(), spanOf(setAt(lodSetsOf(*fragment), unitId))) &&
                        (impl::dumpCompiledTables<format::CompiledJointsUnit>(
                             dna3::ext::image(fragment),
                             unitId,
                             tables,
                             ports,
                             ConstArrayView<impl::CompiledArrays::Held>{trailing, kTrailingArrays},
                             features.floatingPointType,
                             source.memRes) != nullptr);
    return dumped ? Result{Status::Ok} : Result{Status::ModuleRefused, dna3::units::deltaBlock};
}

namespace {

// What a restore copies a compiled Joints unit into: `groups`, then per array the dump wrote its storage, the
// restored unit's own where it keeps the array. An empty array copies nothing, and a null entry is an array kept
// nowhere: an empty one's entry is `none`.
struct RestoredJoints {
    explicit RestoredJoints(MemoryResource* memRes) :
        groups{memRes},
        storage{},
        none{} {
    }

    bool captureKeptGroups(const impl::CompiledArrays& arrays, bool keeps, JointsComputeUnit* target);
    void sizeStorage(const impl::CompiledArrays& arrays, FloatingPointType valueType, JointsComputeUnit* target);

    LaidGroups groups;
    char* storage[kTrailingArrays];
    char none;
};

template<class TVector>
char* storageOf(TVector* elements, char* none) {
    return elements->empty() ? none : reinterpret_cast<char*>(elements->data());
}

// Whether a unit of no group holds no value, rotation row, column slot or write slot, as its compile leaves one: beside
// its kept delta group table it may then hold slot lists alone, which UnitSlotLayout::read bounds and no group reads.
bool onlyGroupsKept(const impl::CompiledArrays& arrays) {
    for (const std::size_t index :
         {kValuesArray, kHalfValuesArray, kRotationElementsArray, kColumnSlotsArray, kWriteSlotsArray}) {
        if (arrays.arrays[index].length != 0u) {
            return false;
        }
    }
    return true;
}

// Captures into `target` a delta group table as long as `arrays` holds where `keeps`, its compile keeping one there, its
// two arrays this one's storage of the table's. False where they differ in length or the unit holds a table its
// compile keeps none of.
bool RestoredJoints::captureKeptGroups(const impl::CompiledArrays& arrays, bool keeps, JointsComputeUnit* target) {
    const std::size_t length = arrays.arrays[kDeltaGroupIdsArray].length;
    if ((arrays.arrays[kDeltaGroupSlotsArray].length != length) || (!keeps && (length != 0u))) {
        return false;
    }
    if (!keeps) {
        return true;
    }
    DeltaGroupUnit* kept = target->deltaGroups.capture(target->memRes, DeltaGroupUnit::Lengths{length});
    if (kept == nullptr) {
        return false;
    }
    storage[kDeltaGroupIdsTrailing] = reinterpret_cast<char*>(kept->ids.data());
    storage[kDeltaGroupSlotsTrailing] = reinterpret_cast<char*>(kept->slots.data());
    return true;
}

// Whether a restored delta group table is one readDeltaGroups captures: its slots each position of the table once, its
// ids ascending, an id the table repeats at its slots ascending.
bool keptGroupsBounded(const DeltaGroupUnit& groups, MemoryResource* memRes) {
    Vector<std::uint8_t> seen{groups.slots.size(), std::uint8_t{}, memRes};
    for (std::size_t s = 0ul; s < groups.slots.size(); ++s) {
        const std::uint32_t slot = groups.slots[s];
        if ((slot >= seen.size()) || (seen[slot] != 0u)) {
            return false;
        }
        seen[slot] = 1u;
        const bool ordered = (s == 0ul) || precedes(groups.ids[s - 1ul], groups.ids[s]) ||
                             ((groups.ids[s - 1ul] == groups.ids[s]) && (groups.slots[s - 1ul] < slot));
        if (!ordered) {
            return false;
        }
    }
    return true;
}

// Sizes the storage this names for `arrays` but the kept delta group table's: `target`'s values (its kernels' slack
// behind them, zero) and elements, the records and lists of `groups`. Its values are of the storage type `valueType`,
// the rig's, as long as the unit's array of that type: the copy refuses a unit whose array of the other type is not
// empty, whether or not it also holds one of this type, so a unit holding only the other type's sizes no value and is
// refused. The values ahead of the slack and the records and lists of `groups` are left as allocated: a restore that
// succeeds has copied its array over every one of them, and one that refuses destroys the unit unread.
void RestoredJoints::sizeStorage(const impl::CompiledArrays& arrays, FloatingPointType valueType, JointsComputeUnit* target) {
    JointStorage& unitStorage = target->storage;
    const bool halves = (valueType == FloatingPointType::HalfFloat);
    const std::size_t length = arrays.arrays[halves ? kHalfValuesArray : kValuesArray].length;
    const std::size_t slack = target->linear.slack();
    if ((length != 0u) && halves) {
        unitStorage.values.resize<std::uint16_t>(length + slack, length);
    } else if (length != 0u) {
        unitStorage.values.resize<float>(length + slack, length);
    }
    groups.laid.resize(arrays.arrays[kGroupsArray].length);
    unitStorage.rotationElements.resize(arrays.arrays[kRotationElementsArray].length);
    groups.columnSlots.resize(arrays.arrays[kColumnSlotsArray].length);
    groups.writeSlots.resize(arrays.arrays[kWriteSlotsArray].length);
    storage[kValuesTrailing] = halves ? storageOf(&unitStorage.values.fp16, &none) : storageOf(&unitStorage.values.fp32, &none);
    storage[kGroupsTrailing] = storageOf(&groups.laid, &none);
    storage[kRotationElementsTrailing] = storageOf(&unitStorage.rotationElements, &none);
    storage[kColumnSlotsTrailing] = storageOf(&groups.columnSlots, &none);
    storage[kWriteSlotsTrailing] = storageOf(&groups.writeSlots, &none);
}

// The writes a laid group bounded declares, its elements at `elements` where it lists them.
std::size_t laidWritesOf(const format::CompiledJointGroup& record, const std::uint8_t* elements, bool quaternionRig) {
    return writesOf(record, (record.type == JointGroupKind::Linear) ? addedRowsOf(record, elements) : 0u, quaternionRig);
}

// The Prepare chunk and a chunk per group of `groups` (bounded) behind it, each over `lods`, the LODs the unit's chunk
// states, a group's reading its columns' slots and writing its write list's, as its compile declares them.
Result declareRestoredChunks(const LaidGroups& groups,
                             const JointsComputeUnit& target,
                             bool quaternionRig,
                             LODRange lods,
                             Ports* ports) {
    ChunkConfig chunkConfig{lods};
    chunkConfig.type = ChunkType::Prepare;
    Result declared = ports->configure(0u, chunkConfig);
    chunkConfig.type = ChunkType::Compute;
    chunkConfig.store = StorePolicy::OverwriteIfExclusive;
    std::size_t columnsOffset = 0ul;
    std::size_t writesOffset = 0ul;
    std::size_t elementsOffset = 0ul;
    for (std::uint32_t g = 0u; declared && (g < groups.laid.size()); ++g) {
        const format::CompiledJointGroup& record = groups.laid[g];
        const std::size_t writes = laidWritesOf(record, target.storage.rotationElements.data() + elementsOffset, quaternionRig);
        declared = ports->read(1u + g,
                               AddressSpace::Control,
                               ConstArrayView<Slot>{groups.columnSlots.data() + columnsOffset, record.columns});
        if (declared) {
            declared = ports->write(1u + g,
                                    AddressSpace::Transform,
                                    ConstArrayView<Slot>{groups.writeSlots.data() + writesOffset, writes});
        }
        if (declared) {
            chunkConfig.size = std::uint32_t{record.rows} * numWalkedColumnsOf(record);
            declared = ports->configure(1u + g, chunkConfig);
        }
        columnsOffset += record.columns;
        writesOffset += writes;
        elementsOffset += (record.listsElements != 0u) ? record.rotations : 0u;
    }
    return declared;
}

// What a restored unit's compile forms beside its storage, from its groups: the rig's rotation sequence and conversion,
// `dense` and its tilings, one per own LOD below the end of `lods`, the LODs the unit's chunk states.
void formRestoredTables(const Fragment& fragment,
                        const LaidGroups& groups,
                        const CompilationMetadata& metadata,
                        LODRange lods,
                        JointsComputeUnit* target) {
    const auto descriptor = fragment.descriptor();
    target->rotationSequence = descriptor.rotationSequence();
    target->conversion = conversionOf(descriptor.rotationSigns(), descriptor.rotationMeasure());
    std::size_t widest = 0ul;
    for (const format::CompiledJointGroup& record : groups.laid) {
        widest = std::max(
            widest,
            std::max<std::size_t>(std::size_t{record.rows} + 4ul * record.rotations, std::size_t{numWalkedColumnsOf(record)}));
    }
    numberDense(widest, target);
    packTilings(lods.end, JointKernels{target->linear, target->quaternion}, &target->tilings);
    target->numLODs = metadata.numLODs;
}

}  // namespace

Result JointsComputeModule::restore(CompileContext* context, ComputeUnit* unit) const {
    auto* target = static_cast<JointsComputeUnit*>(unit);
    const Fragment& fragment = context->fragment();
    const n2io::UnitId unitId = context->unitId();
    const Result refused{Status::ModuleRefused, dna3::units::deltaBlock};
    using Unit = format::CompiledJointsUnit;
    impl::CompiledArrays arrays;
    if (!impl::readCompiledArrays<Unit>(impl::compiledUnitBytes<Unit>(fragment, unitId), &arrays)) {
        return refused;
    }
    const bool groupsLaid = (arrays.arrays[kGroupsArray].length != 0u);
    const LODRange lods = context->lods();
    const ResidentUnits& resident = CompileContextAccess::units(*context);
    const bool keeps = resident.holdsEveryDeclared(unitId) && fragment.unit(dna3::units::deltaGroupIdTable, 0u) &&
                       resident.listedFiner(kJointsUnitTypes, unitId);
    // A compile of no group publishes, and so dumps, a unit only where it keeps the delta group table, a deltaBlocks unit
    // of its own chunk whose rows form no group beside it or not; one keeping it that onlyGroupsKept accepts is its unit.
    if (!groupsLaid && (!keeps || !onlyGroupsKept(arrays))) {
        return refused;
    }
    // `validate` holds the dump's block layout one the module walks, whose fields the rig's sequence's table lays.
    const JointKernels kernels =
        groupsLaid ? kernelsOf(features, config.rotationType, fragment.descriptor().rotationSequence(), config.cpu.prefetch)
                   : JointKernels{};
    target->unit = unitId;
    target->linear = kernels.linear;
    target->quaternion = kernels.quaternion;
    RestoredJoints restored{target->memRes};
    UnitTables<impl::NoCompiledBlock> tables;
    // The read lists in the unit's own numbering, where the fragment's compiled unit holds them for the whole restore
    // (the copy into `restored` takes them into the rig's): what orders the index's slots of an equal number of columns.
    const ConstArrayView<Slot> ownColumns = arrays.view<Slot>(kColumnSlotsArray);
    if (!restored.captureKeptGroups(arrays, keeps, target)) {
        return refused;
    }
    restored.sizeStorage(arrays, features.floatingPointType, target);
    const Result copied = impl::restoreCompiledTables(arrays,
                                                      impl::NoCompiledBlock::Lengths{},
                                                      context->ports(),
                                                      &tables,
                                                      ConstArrayView<char*>{restored.storage, kTrailingArrays},
                                                      features.floatingPointType,
                                                      target->memRes);
    if (!copied) {
        return (copied.status == Status::NotResident) ? copied : refused;
    }
    const DeltaGroupUnit* kept = target->deltaGroups.get();
    if ((kept != nullptr) && !keptGroupsBounded(*kept, target->memRes)) {
        return refused;
    }
    const LaidGroups& groups = restored.groups;
    const bool quaternionRig = (config.rotationType == RotationType::Quaternions);
    if (groupsLaid &&
        !bounded(ConstArrayView<format::CompiledJointGroup>{groups.laid.data(), groups.laid.size()},
                 ConstArrayView<std::uint8_t>{target->storage.rotationElements.data(), target->storage.rotationElements.size()},
                 ConstArrayView<Slot>{groups.columnSlots.data(), groups.columnSlots.size()},
                 ConstArrayView<Slot>{groups.writeSlots.data(), groups.writeSlots.size()},
                 arrays.arrays[kValuesArray].length + arrays.arrays[kHalfValuesArray].length,
                 kernels,
                 quaternionRig)) {
        return refused;
    }
    if (!groupsLaid) {
        return Status::Ok;
    }
    formRestoredTables(fragment, groups, context->metadata(), lods, target);
    const Result declared = declareRestoredChunks(groups, *target, quaternionRig, lods, context->ports());
    return declared ? commitGroups(ConstArrayView<format::CompiledJointGroup>{groups.laid.data(), groups.laid.size()},
                                   ownColumns,
                                   quaternionRig,
                                   features.floatingPointType,
                                   context,
                                   target)
                    : declared;
}

// The unit's chunks are its Prepare chunk and a chunk per group behind it, so the span is the Prepare chunk where it
// begins there, then the groups it covers.
void JointsComputeModule::evaluate(const ComputeUnit* unit,
                                   ComputePoolState* pool,
                                   ComputeState* state,
                                   const Chunk& chunk) const {
    const auto& joints = *static_cast<const JointsComputeUnit*>(unit);
    if ((chunk.ownLod >= joints.tilings.size()) || (chunk.end <= chunk.begin)) {
        return;
    }
    const bool prepares = (chunk.begin == 0u);
    evaluateChunkRange(joints,
                       pool,
                       static_cast<JointsComputeState*>(state),
                       chunk,
                       prepares ? 0u : (chunk.begin - 1u),
                       chunk.end - 1u,
                       prepares);
}

}  // namespace rl5
