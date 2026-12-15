// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Compilation.h"
#include "riglogic5/riglogic/ModuleTable.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/riglogic/Plan.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/riglogic/Slots.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/ScratchBuffer.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

namespace rl5 {

// What a unit is across rebinds: its compilation's id and the rig's module it came from, the same for the unit that
// replaces it under a later generation or another rig of the table, whose module has the same registration.
struct UnitIdentity {
    CompilationId compilation;
    const ModuleInstance* registered;
};

inline bool operator==(const UnitIdentity& a, const UnitIdentity& b) {
    return (a.compilation == b.compilation) && (a.registered->creator == b.registered->creator) &&
           (a.registered->context == b.registered->context);
}

// The floats of one caller's block for `size` at an instance of `numLanes` lanes under the lane widths `widths` its
// stride is formed by, in whole cache lines, formed in 64 bits.
inline std::size_t poolBufferLengthOf(const PoolBufferSize& size, Lane numLanes, const LaneWidths& widths) {
    if (numLanes == 1u) {
        return paddedToCacheLines<float>(lengthOf<float>(size.oneLane));
    }
    const std::uint64_t tile = widths.fits(numLanes) ? std::max(std::uint64_t{size.tiled},
                                                                std::uint64_t{size.perPanelLane} * widths.panelLanes(numLanes))
                                                     : 0u;
    return paddedToCacheLines<float>(lengthOf<float>(std::uint64_t{size.fixed} +
                                                     std::uint64_t{size.perLane} * widths.sizedStride(numLanes) +
                                                     std::uint64_t{size.perVectorLane} * widths.vectorLanes(numLanes) + tile));
}

// Defined where the TU is built under the address sanitizer: gcc's macro, clang's feature test.
#if defined(__SANITIZE_ADDRESS__)
    #define RL5_ADDRESS_SANITIZER
#elif defined(__has_feature)
    #if __has_feature(address_sanitizer)
        #define RL5_ADDRESS_SANITIZER
    #endif
#endif

// Whether the dispatch guards the pool buffer: the one definition the library, its tests and rl5bytes read, the
// RL5_POISON_STATE_BUFFERS it reads being a public definition of the library for that.
#if !defined(NDEBUG) || defined(RL5_POISON_STATE_BUFFERS) || defined(RL5_ADDRESS_SANITIZER)
    #define RL5_POOL_BUFFER_GUARD
#endif

#ifdef RL5_POOL_BUFFER_GUARD
// The floats a caller's block holds past the plan's largest stated pool buffer: each call is handed its unit's
// stated buffer, behind it this guard poisoned, which a unit short of what it states writes or, under the address
// sanitizer, reads: a defect the dispatch terminates on, in Release too.
constexpr std::size_t kPoolBufferGuard = cacheLineAlignment / sizeof(float);
#else
constexpr std::size_t kPoolBufferGuard = 0ul;
#endif

// Whether every float of `guard` still holds the poison, NaN bits alone.
inline bool poolBufferGuardHolds(ConstArrayView<float> guard) {
    for (const float value : guard) {
        std::uint32_t bits = 0u;
        std::memcpy(&bits, &value, sizeof(bits));
        if (bits != 0xFFFFFFFFu) {
            return false;
        }
    }
    return true;
}

// Which LOD every lane of an instance is at, and the lanes at every LOD as the steps walk them.
struct LanePartition {
    Vector<std::uint32_t> lodOfLane;  // per lane: its LOD  [0 0 2 inactive 0]
    // A head per LOD of the rig, then the ranges of consecutive active lanes at it, LOD after LOD, each LOD's
    // ascending: head `lod` names the LOD's ranges among the block's entries, `offset` the index of its first and
    // `numLanes` their number. A range holds a lane, and a LOD at most every other lane, so `rebind` reserves the
    // heads and the fewer of `numLanes` and `numLODs` times half of `numLanes`, rounded up, and setLOD edits them
    // without allocating; evaluate, whose steps may run on several threads at once, only reads them.
    Vector<LaneRange> ranges;  // [{4,2} {6,0} {6,1} {7,0} | {0,2} {4,1} {2,1}]
    Generation generation;     // advanced by every edit  [7]
    std::uint32_t numLODs;     // the rig's, the bound setLOD holds a level to  [4]

    explicit LanePartition(MemoryResource* memRes) :
        lodOfLane{memRes},
        ranges{memRes},
        generation{},
        numLODs{0u} {
    }

    // `numLanes` lanes, those held keeping their LOD and those added at LOD 0, and the ranges of `numLODs_` LODs
    // made anew from them. A new instance's lane generation is the zero its fresh lane lists hold: moved past
    // it so they fill; a kept state's lists hold the previous unit's partition the same way.
    void rebind(Lane numLanes, std::uint32_t numLODs_) {
        if (lodOfLane.size() != numLanes) {
            Vector<std::uint32_t> lods{lengthOf<std::uint32_t>(numLanes), 0u, lodOfLane.get_allocator()};
            std::copy_n(lodOfLane.begin(), std::min(lodOfLane.size(), lods.size()), lods.begin());
            lodOfLane = std::move(lods);
        }
        numLODs = numLODs_;
        ranges.clear();
        const std::size_t numReservedRanges = lengthOf<LaneRange>(
            numLODs + std::min<std::uint64_t>(numLanes, std::uint64_t{numLODs} * ((std::uint64_t{numLanes} + 1u) / 2u)));
        if (ranges.capacity() != numReservedRanges) {
            Vector<LaneRange> reserved{ranges.get_allocator()};
            reserved.reserve(numReservedRanges);
            ranges = std::move(reserved);
        }
        ranges.resize(numLODs, LaneRange{numLODs, 0u});
        for (Lane lane = 0u; lane < numLanes; ++lane) {
            join(lodOfLane[lane], lane);
        }
        ++generation;
    }

    void setLOD(Lane lane, std::uint32_t lod) {
        leave(lodOfLane[lane], lane);
        lodOfLane[lane] = lod;
        join(lod, lane);
        ++generation;
    }

    // Whether `lod` is a LOD of the rig: a lane at none (inactive) is in no range.
    bool ranged(std::uint32_t lod) const {
        return lod < numLODs;
    }

    Vector<LaneRange>::iterator firstRangeOf(std::uint32_t lod) {
        return ranges.begin() + static_cast<std::ptrdiff_t>(ranges[lod].offset);
    }

    // The range of `lod` ending after `lane`: the one holding it, or the first one past it, which may be the LOD's end.
    Vector<LaneRange>::iterator rangeEndingAfter(std::uint32_t lod, Lane lane) {
        const auto first = firstRangeOf(lod);
        return std::lower_bound(first,
                                first + static_cast<std::ptrdiff_t>(ranges[lod].numLanes),
                                lane,
                                [](const LaneRange& range, Lane l) { return range.offset + range.numLanes <= l; });
    }

    // The heads after a range of `lod` is inserted (`grown`) or erased.
    void moveHeads(std::uint32_t lod, bool grown) {
        ranges[lod].numLanes = grown ? (ranges[lod].numLanes + 1u) : (ranges[lod].numLanes - 1u);
        for (std::uint32_t later = lod + 1u; later < numLODs; ++later) {
            ranges[later].offset = grown ? (ranges[later].offset + 1u) : (ranges[later].offset - 1u);
        }
    }

    // `lane`, at `lod`, enters it: joined to the range ending at it, to the one starting after it, to both (merged), or
    // opened as a range of its own.
    void join(std::uint32_t lod, Lane lane) {
        if (!ranged(lod)) {
            return;
        }
        const auto next = rangeEndingAfter(lod, lane);
        const auto first = firstRangeOf(lod);
        const bool joinsPrevious = (next != first) && ((next - 1)->offset + (next - 1)->numLanes == lane);
        const bool joinsNext = (next != first + static_cast<std::ptrdiff_t>(ranges[lod].numLanes)) && (next->offset == lane + 1u);
        if (joinsPrevious && joinsNext) {
            (next - 1)->numLanes = next->offset + next->numLanes - (next - 1)->offset;
            ranges.erase(next);
            moveHeads(lod, false);
        } else if (joinsPrevious) {
            ++(next - 1)->numLanes;
        } else if (joinsNext) {
            next->offset = lane;
            ++next->numLanes;
        } else {
            assert(ranges.size() < ranges.capacity());
            ranges.insert(next, LaneRange{lane, 1u});
            moveHeads(lod, true);
        }
    }

    // `lane`, still at `lod`, leaves it: its range dropped, shortened or split around it.
    void leave(std::uint32_t lod, Lane lane) {
        if (!ranged(lod)) {
            return;
        }
        const auto range = rangeEndingAfter(lod, lane);
        const Lane end = range->offset + range->numLanes;
        if ((range->offset == lane) && (range->numLanes == 1u)) {
            ranges.erase(range);
            moveHeads(lod, false);
        } else if (range->offset == lane) {
            ++range->offset;
            --range->numLanes;
        } else if (end == lane + 1u) {
            --range->numLanes;
        } else {
            range->numLanes = lane - range->offset;
            assert(ranges.size() < ranges.capacity());
            ranges.insert(range + 1, LaneRange{lane + 1u, end - (lane + 1u)});
            moveHeads(lod, true);
        }
    }

    // The ranges of `lod`, a LOD of the rig.
    ConstArrayView<LaneRange> rangesAt(std::uint32_t lod) const {
        assert(ranged(lod));
        return ConstArrayView<LaneRange>{ranges.data() + ranges[lod].offset, ranges[lod].numLanes};
    }
};

// An instance's values in every address space, slot-major `[slot][lane]` rows.
struct SpaceValues {
    Lane laneStride;  // lanes per row  [8 for 5 lanes under AVX, 1 for one lane]
    // Per scalar space, by its index, its slots' rows end to end; a block space holds no rows and has no entry.
    // [Control: 1200 x 8]
    AlignedMatrix<float> spaces;

    explicit SpaceValues(MemoryResource* memRes) :
        laneStride{0u},
        spaces{memRes} {
        spaces.reserve(kNumScalarSpaces);
        for (std::size_t i = 0ul; i < kNumScalarSpaces; ++i) {
            spaces.emplace_back();
        }
    }

    // A row of a scalar space: the library's own code names the space, so an assert, not a check.
    float* row(AddressSpace addressSpace, Slot slot) {
        assert(isScalar(addressSpace));
        return spaces[spaceIndex(addressSpace)].data() + address(slot, 0u, laneStride);
    }

    const float* row(AddressSpace addressSpace, Slot slot) const {
        assert(isScalar(addressSpace));
        return spaces[spaceIndex(addressSpace)].data() + address(slot, 0u, laneStride);
    }

    // The rows held, of `from` lanes, become rows of `lanes` lanes at `stride`: the lanes of both keep their
    // values; grown slots start neutral, and so does every lane past the kept ones where the rows move to
    // another stride or the lane count changes. Rows of another length move to a block of exactly that length:
    // an instance holds the bytes one created at its counts on the rig as it stands holds, whatever rebinds
    // brought it there.
    void rebind(const SlotTables& tables, Lane from, Lane lanes, Lane stride, MemoryResource* memRes) {
        const Lane previous = laneStride;
        const Lane kept = std::min(from, lanes);
        const Lane copied = ((stride == previous) && (lanes == from)) ? stride : kept;
        laneStride = stride;
        for (std::size_t s = 0ul; s < spaces.size(); ++s) {
            const auto space = static_cast<AddressSpace>(s);
            auto& rows = spaces[s];
            const std::size_t length = tables.lengths[s];
            const std::size_t floats = lengthOf<float>(length, stride);
            const std::size_t held = std::min<std::size_t>(rows.size() / ((previous == 0u) ? 1ul : previous), length);
            if ((stride != previous) || (rows.size() != floats)) {
                AlignedVector<float> moved{floats, 0.0f, memRes};
                for (std::size_t slot = 0ul; slot < held; ++slot) {
                    float* to = moved.data() + address(static_cast<Slot>(slot), 0u, stride);
                    std::copy_n(rows.data() + address(static_cast<Slot>(slot), 0u, previous), copied, to);
                    std::fill(to + copied, to + stride, neutralValue(tables.neutralIsOne(space, static_cast<Slot>(slot))));
                }
                rows = std::move(moved);
            } else {
                for (std::size_t slot = 0ul; (lanes != from) && (slot < held); ++slot) {
                    float* to = row(space, static_cast<Slot>(slot));
                    std::fill(to + kept, to + stride, neutralValue(tables.neutralIsOne(space, static_cast<Slot>(slot))));
                }
            }
            if (held == length) {
                continue;
            }
            // The grown slots at the space's shared neutral, then Transform's at its one place at 1.
            std::fill_n(row(space, static_cast<Slot>(held)),
                        (length - held) * stride,
                        neutralValue(tables.neutralIsOne(space, Slot{0u})));
            const Slot jointStride = tables.slots.transformLayout.stride;
            const Slot onePlace = (space == AddressSpace::Transform) ? tables.onePlace() : jointStride;
            for (std::size_t slot = (onePlace == jointStride) ? length : firstSlotAt(held, onePlace, jointStride); slot < length;
                 slot += jointStride) {
                std::fill_n(row(space, static_cast<Slot>(slot)), stride, neutralValue(true));
            }
        }
    }

    // Every held row's value at `source`, written at `destination`.
    void copyLane(Lane destination, Lane source) {
        for (AlignedVector<float>& rows : spaces) {
            for (std::size_t first = 0ul; first < rows.size(); first += laneStride) {
                rows[first + destination] = rows[first + source];
            }
        }
    }

    // The rows held of a scalar space: the slots it had at the instance's rebind.
    std::size_t rows(std::size_t space) const {
        assert(space < kNumScalarSpaces);
        return spaces[space].size() / laneStride;
    }
};

// A state an instance holds and what its unit is across rebinds; its identity's module alone can destroy it.
struct UnitState {
    UnitIdentity identity;
    ComputeState* state;  // null once taken out for the unit that replaces its own
};

// The published units' working states in one instance, one block on the instance's memory resource: a record per held
// state in the rig's order, then per published unit the index of its record among them, `kNoIndex` where it holds
// none: an index into the records of the same block, which hold every state once, so a dispatch finds its unit's state
// at once. At most `kNoIndex` units hold a state, so the largest index is `kNoIndex - 1`. A unit holding none may hold
// carried bytes instead (`holdCarried`): its index is then `numHeld` plus the cache line they open at in the
// instance's carried block, so the one index a dispatch reads names either.
struct UnitStates {
    static constexpr std::uint16_t kNoIndex = 0xFFFFu;

    UnitState* held;         // [{jointsLOD0, &joints, state} {mlLOD0, &ml, state}] then the indices [0 none none 1]
    std::uint32_t numUnits;  // the published units  [14]
    std::uint32_t numHeld;   // the states held  [2]

    UnitStates() :
        held{nullptr},
        numUnits{0u},
        numHeld{0u} {
    }

    UnitStates(const UnitStates&) = delete;
    UnitStates& operator=(const UnitStates&) = delete;

    std::size_t bytes() const {
        return std::size_t{numHeld} * sizeof(UnitState) + std::size_t{numUnits} * sizeof(std::uint16_t);
    }

    std::uint16_t* indices() const {
        return reinterpret_cast<std::uint16_t*>(held + numHeld);
    }

    // The state of the published unit `unitIndex`; null where it holds none.
    ComputeState* stateOf(std::size_t unitIndex) const {
        const std::uint16_t index = indices()[unitIndex];
        return (index < numHeld) ? held[index].state : nullptr;
    }

    // The cache line the carried bytes of the published unit `unitIndex` open at; `kNoIndex` where it holds none.
    std::size_t carriedLineOf(std::size_t unitIndex) const {
        const std::uint16_t index = indices()[unitIndex];
        return ((index < numHeld) || (index == kNoIndex)) ? std::size_t{kNoIndex} : (std::size_t{index} - numHeld);
    }

    // The published unit `unitIndex`, holding no state, holds carried bytes opening at cache line `line`; refused,
    // nothing held, where `numHeld` plus `line` reaches `kNoIndex`: an index is never truncated.
    bool holdCarried(std::size_t unitIndex, std::size_t line) {
        assert(indices()[unitIndex] == kNoIndex);
        if (line >= std::size_t{kNoIndex} - numHeld) {
            return false;
        }
        indices()[unitIndex] = static_cast<std::uint16_t>(numHeld + line);
        return true;
    }

    // Every state destroyed and the block given back to `memRes`, the one it was made on.
    void destroyAll(MemoryResource* memRes) {
        for (std::uint32_t h = 0u; h < numHeld; ++h) {
            if (held[h].state != nullptr) {
                held[h].identity.registered->computeModule->destroyState(held[h].state, memRes);
            }
        }
        if (held != nullptr) {
            AlignedAllocator<char>{memRes}.deallocateObject(reinterpret_cast<char*>(held), bytes());
        }
        held = nullptr;
        numUnits = 0u;
        numHeld = 0u;
    }

    // `states`, one per published unit, null where it holds none, each held with `identityOf` its unit, on `memRes`;
    // the states held before are destroyed or taken out already.
    template<typename TIdentityOf>
    void hold(const Vector<ComputeState*>& states, TIdentityOf identityOf, MemoryResource* memRes) {
        assert(held == nullptr);
        numUnits = static_cast<std::uint32_t>(states.size());
        numHeld = static_cast<std::uint32_t>(
            std::count_if(states.begin(), states.end(), [](const ComputeState* state) { return state != nullptr; }));
        // The states counted, none indexed yet: the last of them takes index `numHeld - 1`.
        assert(numHeld <= kNoIndex);
        if (numUnits == 0u) {
            return;
        }
        held = reinterpret_cast<UnitState*>(AlignedAllocator<char>{memRes}.allocateObject(bytes()));
        std::uint16_t h = 0u;
        for (std::uint32_t u = 0u; u < numUnits; ++u) {
            std::uint16_t index = kNoIndex;
            if (states[u] != nullptr) {
                new (held + h) UnitState{identityOf(u), states[u]};
                index = h++;
            }
            new (indices() + u) std::uint16_t{index};
        }
    }

    // The state held for `identity`, taken out where it is compatible with `unit` at `lanes`; null where
    // none is held or it is not. Looked for at the unit `at` first, where the units publish alike.
    ComputeState* takeCompatible(std::size_t at, const UnitIdentity& identity, const ComputeUnit* unit, Lane lanes) {
        std::uint32_t start = 0u;
        for (std::size_t u = at; u < numUnits; ++u) {
            if (indices()[u] < numHeld) {
                start = indices()[u];
                break;
            }
        }
        for (std::uint32_t n = 0u; n < numHeld; ++n) {
            UnitState& candidate = held[(start + n) % numHeld];
            if (candidate.identity == identity) {
                ComputeState* state = candidate.state;
                if ((state == nullptr) || !state->compatible(unit, lanes)) {
                    return nullptr;
                }
                candidate.state = nullptr;
                return state;
            }
        }
        return nullptr;
    }
};

// Defined here so RigLogic, a friend, rebinds the instance without accessors in the public header.
struct RigInstance::Impl {
    MemoryResource* memRes;      // what the instance, its values and its states allocate on
    Lane numLanes;               // the characters it evaluates, one per lane  [5]
    std::uint32_t numThreads;    // the callers that evaluate it at once, a pool buffer each  [1]
    Generation boundGeneration;  // the rig generation it rebound at; evaluate under another is refused  [12]
    const SlotTables* tables;    // the rig's  [&rig.pImpl->tables]
    // The rig's plans at its rebind, good while `current()`: a schedule that swaps them advances the generation.
    const EvaluationPlan::Impl* plan;
    LanePartition partition;  // which LOD each lane is at and the lane ranges per LOD  [5 lanes, 2 ranges at LOD 0]
    SpaceValues values;       // every scalar space's `[slot][lane]` rows at `laneStride`  [Control 1200 x 8]
    UnitStates states;        // those of the published units that hold one  [2 of 38]
    // One block a caller of `numThreads`, `poolBufferPerCaller` floats each, end to end: the `ComputePoolState::buffer` of every
    // `ComputeModule::evaluate`, sized at rebind, member by member, from the pool buffers the plan's dispatches ask for;
    // at one lane the block opens with the carried bytes (`carriedSize`), zeroed at rebind, the callers' pool buffers
    // behind them.
    ScratchBuffer poolBuffers;
    std::size_t poolBufferPerCaller;

    // The bytes the block holds ahead of its callers' pool buffers, never stored: a member would cost every instance its
    // bytes.
    std::size_t carriedSize() const {
        return (poolBuffers.size() - (poolBufferPerCaller * numThreads)) * sizeof(float);
    }

    float* poolBufferOf(std::uint32_t thread) {
        return poolBuffers.data() + (carriedSize() / sizeof(float)) + thread * poolBufferPerCaller;
    }

    // The carried bytes of the published unit `unitIndex` (`UnitStates::carriedLineOf`); null where it holds none.
    char* carriedOf(std::size_t unitIndex) {
        const std::size_t line = states.carriedLineOf(unitIndex);
        return (line == UnitStates::kNoIndex) ? nullptr
                                              : (reinterpret_cast<char*>(poolBuffers.data()) + line * cacheLineAlignment);
    }

    // The LOD of every lane, `ComputePoolState::lod`'s view.
    ConstArrayView<std::uint32_t> lods() const {
        return ConstArrayView<std::uint32_t>{partition.lodOfLane.data(), numLanes};
    }

    // No lane, no thread and no rig: `RigLogic::reconfigure` lays it out.
    explicit Impl(MemoryResource* memRes_) :
        memRes{memRes_},
        numLanes{0u},
        numThreads{0u},
        boundGeneration{},
        tables{nullptr},
        plan{nullptr},
        partition{memRes_},
        values{memRes_},
        states{},
        poolBuffers{memRes_},
        poolBufferPerCaller{0ul} {
    }

    ~Impl() {
        states.destroyAll(memRes);
    }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    // Another generation's slots, units and plans are not the ones its rows, states and lane lists were made for.
    bool current() const {
        return (tables != nullptr) && (tables->generation == boundGeneration);
    }

    // The module-written slots of `lane` at their neutral, bounded by the rows held: a strided walk over the
    // slot-major values, a run of written bits at a time. A slot-major pass over several switching lanes at the next
    // evaluate measured cheaper only from 8 lanes switching at once.
    void reset(Lane lane) {
        const Lane stride = values.laneStride;
        const Slot jointStride = tables->slots.transformLayout.stride;
        for (std::size_t s = 0ul; s < std::min(plan->moduleWritten.size(), kNumScalarSpaces); ++s) {
            const Vector<std::uint64_t>& written = plan->moduleWritten[s];
            if (written.empty()) {
                continue;
            }
            const auto space = static_cast<AddressSpace>(s);
            // A space's slots share one neutral, Transform's but at its one place: a run is filled whole, then its
            // slots at that place.
            const float shared = neutralValue(tables->neutralIsOne(space, Slot{0u}));
            const Slot onePlace = (space == AddressSpace::Transform) ? tables->onePlace() : jointStride;
            const std::size_t held = values.rows(s);
            float* const rows = values.spaces[s].data();
            const std::size_t words = std::min(written.size(), (held + 63u) >> 6u);
            for (std::size_t word = 0ul; word < words; ++word) {
                std::uint64_t bits = written[word];
                while (bits != 0u) {
                    const std::size_t low = lowestBit(bits);
                    // The run's bits are 0 in `after`, the first unwritten slot past it 1.
                    const std::uint64_t after = ~(bits >> low);
                    const std::size_t high = (after == 0u) ? 64ul : low + lowestBit(after);
                    std::size_t slot = (word << 6u) + low;
                    if (slot >= held) {
                        break;
                    }
                    const std::size_t last = std::min((word << 6u) + high, held);
                    const std::size_t first = slot;
                    for (std::size_t at = address(static_cast<Slot>(slot), lane, stride); slot < last; ++slot, at += stride) {
                        rows[at] = shared;
                    }
                    if (onePlace != jointStride) {
                        for (slot = firstSlotAt(first, onePlace, jointStride); slot < last; slot += jointStride) {
                            rows[address(static_cast<Slot>(slot), lane, stride)] = neutralValue(true);
                        }
                    }
                    bits = (high == 64ul) ? 0u : (bits & (~std::uint64_t{0u} << high));
                }
            }
        }
    }
};

}  // namespace rl5
