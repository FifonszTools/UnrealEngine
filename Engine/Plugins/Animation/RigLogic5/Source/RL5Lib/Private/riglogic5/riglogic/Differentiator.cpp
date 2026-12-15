// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/riglogic/Differentiator.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Differentiation.h"
#include "riglogic5/riglogic/Instances.h"
#include "riglogic5/riglogic/Plan.h"
#include "riglogic5/riglogic/RigLogic.h"
#include "riglogic5/riglogic/Slots.h"
#include "riglogic5/utils/DerivativePolicy.h"

#include <tdm/Quat.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace {

// The first scalar of every address space, the scalar spaces end to end; a block space holds none.
struct ScalarBases {
    std::uint32_t first[kNumAddressSpaces + 1ul];

    explicit ScalarBases(const SlotTables& tables) {
        first[0] = 0u;
        for (std::size_t s = 0ul; s < kNumAddressSpaces; ++s) {
            const std::uint32_t length = isScalar(static_cast<AddressSpace>(s)) ? tables.lengths[s] : 0u;
            first[s + 1ul] = first[s] + length;
        }
    }

    std::uint32_t of(AddressSpace addressSpace, Slot slot) const {
        return first[spaceIndex(addressSpace)] + slot;
    }

    std::uint32_t total() const {
        return first[kNumAddressSpaces];
    }
};

// `length` elements of T that the composition's uint32 offsets address, one past the last included: a length they
// would wrap over ends the process.
template<typename T>
std::size_t addressed(std::uint64_t length) {
    return lengthOf<T, std::uint32_t>(length + 1u) - 1ul;
}

void clear(JacobianComposition& work, const ScalarBases& bases, const TransformLayout& layout, std::size_t numVariables) {
    const std::uint32_t scalarLength = bases.total();
    const bool quaternions = (layout.rotationType == RotationType::Quaternions);
    work.quadStride = quaternions ? layout.stride : 0u;
    work.quadOffset = layout.rotationOffset;
    work.products.clear();
    work.rotations.clear();
    work.composedRotations.clear();
    work.lastProducts.assign(quaternions ? scalarLength : 0u, kNone);
    work.writers.assign(quaternions ? scalarLength : 0u, std::uint8_t{0u});
    work.lastStoring.assign(quaternions ? scalarLength : 0u, kNone);
    work.steps.clear();
    work.readScalars.clear();
    work.writeScalars.clear();
    work.entries.clear();
    work.stepValues.clear();
    work.factors.clear();
    work.factorRows.clear();
    work.rowSums.clear();
    work.columns.clear();
    work.values.clear();
    work.sums.assign(numVariables, 0.0f);
    work.rows.assign(scalarLength, JacobianRow{0u, 0u});
    work.marks.assign(scalarLength, std::uint8_t{0u});
    work.unstated = false;
    work.lastWriters.assign(scalarLength, kNone);
    work.firstScalars.assign(bases.first, bases.first + kNumAddressSpaces + 1ul);
    work.readIndices.resize(scalarLength);
    work.writeIndices.resize(scalarLength);
    work.listed.clear();
    work.isListed.assign(numVariables, std::uint8_t{0u});
}

// A row's variables, listed among those of the row being laid out.
void listColumns(JacobianComposition& work, JacobianRow row) {
    for (std::uint32_t i = row.first; i < row.first + row.length; ++i) {
        const std::uint32_t column = work.columns[i];
        if (work.isListed[column] == 0u) {
            work.isListed[column] = 1u;
            work.listed.push_back(column);
        }
    }
}

// The row being laid out, an entry per variable listed whatever value a request sums into it, appended to the rows'
// entries.
JacobianRow layOutRow(JacobianComposition& work) {
    const std::size_t length = addressed<float>(std::uint64_t{work.columns.size()} + work.listed.size());
    JacobianRow row{static_cast<std::uint32_t>(work.columns.size()), static_cast<std::uint32_t>(work.listed.size())};
    for (const std::uint32_t column : work.listed) {
        work.columns.push_back(column);
        work.isListed[column] = 0u;
    }
    work.values.resize(length, 0.0f);
    work.listed.clear();
    return row;
}

// Where a scalar stands in the quaternion its joint's rotation holds, x first; four and past for a scalar of none.
std::uint32_t quadPlace(const JacobianComposition& work, std::uint32_t scalar) {
    const std::uint32_t first = work.firstScalars[spaceIndex(AddressSpace::Transform)];
    if ((work.quadStride == 0u) || (scalar < first) || (scalar >= work.firstScalars[spaceIndex(AddressSpace::Transform) + 1ul])) {
        return 4u;
    }
    return ((scalar - first) % work.quadStride) - work.quadOffset;
}

// A variable's own row: one at its column, beside the columns of the earlier variables naming the same control. No
// request sums it, so its values are written here.
void seed(JacobianComposition& work, std::uint32_t scalar, std::uint32_t column) {
    const JacobianRow held = work.rows[scalar];
    listColumns(work, held);
    work.isListed[column] = 1u;
    work.listed.push_back(column);
    const JacobianRow row = layOutRow(work);
    std::fill_n(work.values.data() + row.first, row.length, 1.0f);
    work.rows[scalar] = row;
    work.marks[scalar] = static_cast<std::uint8_t>(work.marks[scalar] | kVariable | kFollowsVariables);
}

// A declared chunk's port list flattened to scalars in the order `LocalJacobian::add` indexes it, appended; false for
// a list holding a block space, whose components nothing here composes.
bool flatten(PortLists ports, const ScalarBases& bases, Vector<std::uint32_t>* scalars) {
    for (std::size_t p = 0ul; p < ports.length(); ++p) {
        const PortView port = ports[p];
        if (!isScalar(port.addressSpace)) {
            return false;
        }
        for (const Slot slot : port.slots) {
            scalars->push_back(bases.of(port.addressSpace, slot));
        }
    }
    return true;
}

ConstArrayView<std::uint32_t> listFrom(const Vector<std::uint32_t>& scalars, std::size_t first) {
    return ConstArrayView<std::uint32_t>{scalars.data() + first, scalars.size() - first};
}

// Where a flattened list holds each of its scalars.
void place(ConstArrayView<std::uint32_t> scalars, Vector<std::uint32_t>* indices) {
    for (std::size_t i = 0ul; i < scalars.size(); ++i) {
        (*indices)[scalars[i]] = static_cast<std::uint32_t>(i);
    }
}

// The place of a slot in a flattened list of the step in flight, all ones where the list does not hold it.
std::uint32_t placeOf(const JacobianComposition* work,
                      ConstArrayView<std::uint32_t> scalars,
                      const Vector<std::uint32_t>& indices,
                      AddressSpace addressSpace,
                      Slot slot) {
    const std::size_t space = spaceIndex(addressSpace);
    if (space >= kNumAddressSpaces) {
        return ~std::uint32_t{0u};
    }
    const std::uint32_t scalar = work->firstScalars[space] + slot;
    if (scalar >= work->firstScalars[space + 1ul]) {
        return ~std::uint32_t{0u};
    }
    const std::uint32_t index = indices[scalar];
    return ((index < scalars.size()) && (scalars[index] == scalar)) ? index : ~std::uint32_t{0u};
}

// The steps on the way to the requested space by their chunks' declared ports, latest first: a step writing a scalar
// the space reads, other than a variable, and through it every scalar the step reads; a scalar the step overwrites reaches
// the space no further back. A Prepare step writes none.
void markPath(const Vector<PlanStep>& records,
              const Vector<PublishedUnit>& units,
              const ScalarBases& bases,
              AddressSpace addressSpace,
              Slot length,
              JacobianComposition& work) {
    for (Slot slot = 0u; slot < length; ++slot) {
        std::uint8_t& marks = work.marks[bases.of(addressSpace, slot)];
        marks = static_cast<std::uint8_t>(marks | kReachesOutputs);
    }
    work.stepMarks.assign(records.size(), std::uint8_t{0u});
    for (std::size_t i = records.size(); i-- > 0ul;) {
        const PlanStep& record = records[i];
        const UnitPorts& ports = *units[record.unitIndex].ports;
        bool reaches = false;
        for (std::size_t s = 0ul; s < kNumAddressSpaces; ++s) {
            const auto space = static_cast<AddressSpace>(s);
            if (!isScalar(space)) {
                continue;
            }
            for (const Slot slot : ports.writes(record.chunk, s)) {
                const std::uint32_t scalar = bases.of(space, slot);
                const std::uint8_t marks = work.marks[scalar];
                reaches = reaches || ((marks & (kReachesOutputs | kVariable)) == kReachesOutputs);
                if (records[i].overwrites) {
                    work.marks[scalar] = static_cast<std::uint8_t>(marks & ~kReachesOutputs);
                }
                if ((quadPlace(work, scalar) < 4u) && (work.lastStoring[scalar] == kNone)) {
                    work.writers[scalar] = static_cast<std::uint8_t>(std::min(work.writers[scalar] + 1, 2));
                    if (records[i].overwrites) {
                        work.lastStoring[scalar] = static_cast<std::uint32_t>(i);
                    }
                }
                if (work.lastWriters[scalar] == kNone) {
                    work.lastWriters[scalar] = static_cast<std::uint32_t>(i);
                }
            }
        }
        if (!reaches) {
            continue;
        }
        work.stepMarks[i] = kOnPath;
        for (std::size_t s = 0ul; s < kNumAddressSpaces; ++s) {
            const auto space = static_cast<AddressSpace>(s);
            if (!isScalar(space)) {
                continue;
            }
            for (const Slot slot : ports.reads(record.chunk, s)) {
                std::uint8_t& marks = work.marks[bases.of(space, slot)];
                marks = static_cast<std::uint8_t>(marks | kReachesOutputs);
            }
        }
    }
}

// What follows the variables by the declared ports, in plan order and before any module is asked: every scalar
// written by a step that reads a variable or a scalar so written. A step reading a block is taken to follow. A step
// that overwrites and does not follow leaves its scalars following nothing, whatever wrote them before it. A step is
// marked by what its reads followed as it ran, which a later writer of a scalar it read at a stage does not change.
void markFollowers(const Vector<PlanStep>& records,
                   const Vector<PublishedUnit>& units,
                   const ScalarBases& bases,
                   JacobianComposition& work) {
    for (std::size_t i = 0ul; i < records.size(); ++i) {
        const PlanStep& record = records[i];
        const UnitPorts& ports = *units[record.unitIndex].ports;
        bool follows = false;
        const PortLists readLists = ports.readLists(record.chunk);
        for (std::size_t readIndex = 0ul; readIndex < readLists.length(); ++readIndex) {
            const PortView port = readLists[readIndex];
            if (!isScalar(port.addressSpace)) {
                follows = true;
                continue;
            }
            for (const Slot slot : port.slots) {
                follows = follows || ((work.marks[bases.of(port.addressSpace, slot)] & kFollowsVariables) != 0u);
            }
        }
        if (follows) {
            work.stepMarks[i] = static_cast<std::uint8_t>(work.stepMarks[i] | kFollowed);
        }
        if (!follows && !records[i].overwrites) {
            continue;
        }
        const PortLists writeLists = ports.writeLists(record.chunk);
        for (std::size_t writeIndex = 0ul; writeIndex < writeLists.length(); ++writeIndex) {
            const PortView port = writeLists[writeIndex];
            if (!isScalar(port.addressSpace)) {
                continue;
            }
            for (const Slot slot : port.slots) {
                std::uint8_t& marks = work.marks[bases.of(port.addressSpace, slot)];
                if (!follows) {
                    marks = ((marks & kVariable) != 0u) ? marks : static_cast<std::uint8_t>(marks & ~kFollowsVariables);
                    continue;
                }
                marks = static_cast<std::uint8_t>(marks | kFollowsVariables);
            }
        }
    }
}

// Whether more than one step writes into the quaternion whose x is `quad` from the last one storing it on: a quad is
// written whole, so its four scalars count the same steps and any of them answers for it.
bool shared(const JacobianComposition& work, std::uint32_t quad) {
    for (std::uint32_t k = 0u; k < 4u; ++k) {
        if (work.writers[quad + k] > 1u) {
            return true;
        }
    }
    return false;
}

// Whether a step after `step` overwrites the quaternion whose x is `quad`: the slot's product starts anew there, with
// nothing in it of the steps up to `step`.
bool storedOver(const JacobianComposition& work, std::uint32_t quad, std::size_t step) {
    const std::uint32_t last = work.lastStoring[quad];
    return (last != kNone) && (last > step);
}

// Whether the step, `step` of the plan and `writes` its chunk's, writes into a quaternion, other than a variable or one stored
// over, a scalar of which follows the variables: the product its writers compose needs this step's rotation, whatever its own
// reads follow. Asked of a step whose reads follow none: a scalar of its quad that follows was written by another step, so the
// quad is one several steps write.
bool sharesAQuad(PortLists writes, std::size_t step, const ScalarBases& bases, const JacobianComposition& work) {
    if (work.quadStride == 0u) {
        return false;
    }
    for (std::size_t w = 0ul; w < writes.length(); ++w) {
        const PortView port = writes[w];
        if (port.addressSpace != AddressSpace::Transform) {
            continue;
        }
        for (const Slot slot : port.slots) {
            const std::uint32_t scalar = bases.of(port.addressSpace, slot);
            const std::uint32_t place = quadPlace(work, scalar);
            if (place >= 4u) {
                continue;
            }
            const std::uint32_t quad = scalar - place;
            if (((work.marks[quad] & kVariable) != 0u) || storedOver(work, quad, step)) {
                continue;
            }
            for (std::uint32_t k = 0u; k < 4u; ++k) {
                if ((work.marks[quad + k] & kFollowsVariables) != 0u) {
                    return true;
                }
            }
        }
    }
    return false;
}

// A step that overwrites and is not asked: the rows its scalars held, of the writers before it, are none after it; a
// variable keeps its own.
void dropStored(PortLists writes, const ScalarBases& bases, JacobianComposition& work) {
    for (std::size_t w = 0ul; w < writes.length(); ++w) {
        const PortView port = writes[w];
        if (!isScalar(port.addressSpace)) {
            continue;
        }
        for (const Slot slot : port.slots) {
            const std::uint32_t scalar = bases.of(port.addressSpace, slot);
            if ((work.marks[scalar] & kVariable) == 0u) {
                work.rows[scalar] = JacobianRow{0u, 0u};
            }
        }
    }
}

// A step that is not asked states no rotation: the rows every quad it writes, other than a variable's, takes from
// the steps after it lack the rotation it multiplied in or stored, until a step that is asked overwrites the quad.
void markUnstated(PortLists writes, const ScalarBases& bases, JacobianComposition& work) {
    if (work.quadStride == 0u) {
        return;
    }
    for (std::size_t w = 0ul; w < writes.length(); ++w) {
        const PortView port = writes[w];
        if (port.addressSpace != AddressSpace::Transform) {
            continue;
        }
        for (const Slot slot : port.slots) {
            const std::uint32_t scalar = bases.of(port.addressSpace, slot);
            if ((quadPlace(work, scalar) < 4u) && ((work.marks[scalar] & kVariable) == 0u)) {
                work.marks[scalar] = static_cast<std::uint8_t>(work.marks[scalar] | kUnstated);
                work.unstated = true;
            }
        }
    }
}

// Whether the scalar is of a quad that holds a row and lacks a rotation: chained, its rows are not the slot's.
bool lacksARotation(const JacobianComposition& work, std::uint32_t scalar) {
    if ((work.marks[scalar] & kUnstated) == 0u) {
        return false;
    }
    const std::uint32_t quad = scalar - quadPlace(work, scalar);
    for (std::uint32_t k = 0u; k < 4u; ++k) {
        if (work.rows[quad + k].length != 0u) {
            return true;
        }
    }
    return false;
}

// Whether the step in flight writes a variable it also reads.
bool readsAVariableItWrites(const JacobianComposition& work) {
    for (const std::uint32_t scalar : work.writeList) {
        const std::uint32_t read = work.readIndices[scalar];
        if (((work.marks[scalar] & kVariable) != 0u) && (read < work.readList.size()) && (work.readList[read] == scalar)) {
            return true;
        }
    }
    return false;
}

// Whether the step in flight, `step` of the plan, reads a scalar other than a variable that a later step writes.
bool readsAheadOfAWriter(const JacobianComposition& work, std::size_t step) {
    for (const std::uint32_t scalar : work.readList) {
        const std::uint32_t last = work.lastWriters[scalar];
        if (((work.marks[scalar] & kVariable) == 0u) && (last != kNone) && (last > step)) {
            return true;
        }
    }
    return false;
}

// The chain rule over one step, laid out: its entries grouped by write, each written scalar's row its entries times
// the rows of the scalars they read. The rows take effect once every one is laid out, so a chunk reading a slot it
// also writes chains what it found there, and each adds to the row its scalar holds; a variable keeps its own. A quad
// the step multiplies its rotation r into, found holding s, takes d(r * s) = dr * s + r * ds; the first product of a
// slot found the identity and keeps the step's rows. A step that overwrites (`overwrites`) replaces: its row is the scalar's,
// none where it adds no entry on it, and the rotation it states is the slot's, the product starting anew. An entry
// reading a quad that lacks a rotation refuses the step. `step` is the step's place in the plan.
Result
layOutStep(std::size_t firstEntry, std::size_t firstProduct, std::size_t step, bool overwrites, JacobianComposition& work) {
    const std::size_t writeLength = work.writeList.size();
    work.factorOffsets.assign(writeLength, 0u);
    for (std::size_t e = firstEntry; e < work.entries.size(); ++e) {
        ++work.factorOffsets[work.entries[e].write];
    }
    const std::size_t factorLength =
        addressed<JacobianRow>(std::uint64_t{work.factors.size()} + (work.entries.size() - firstEntry));
    const auto firstFactor = static_cast<std::uint32_t>(work.factors.size());
    std::uint32_t first = firstFactor;
    for (std::size_t write = 0ul; write < writeLength; ++write) {
        const std::uint32_t length = work.factorOffsets[write];
        work.factorOffsets[write] = first;
        first += length;
    }
    work.factors.resize(factorLength);
    work.factorRows.resize(factorLength);
    for (std::size_t e = firstEntry; e < work.entries.size(); ++e) {
        StepEntry& entry = work.entries[e];
        entry.factor = work.factorOffsets[entry.write]++;
        work.factors[entry.factor] = work.stepValues[e - firstEntry];
        work.factorRows[entry.factor] = work.rows[work.readList[entry.read]];
    }
    first = firstFactor;
    work.stepRows.assign(writeLength, JacobianRow{kNone, 0u});
    for (std::size_t write = 0ul; write < writeLength; ++write) {
        const std::uint32_t end = work.factorOffsets[write];
        const std::uint32_t scalar = work.writeList[write];
        if ((end != first) && ((work.marks[scalar] & kVariable) == 0u)) {
            for (std::uint32_t f = first; f < end; ++f) {
                listColumns(work, work.factorRows[f]);
            }
            const JacobianRow row = layOutRow(work);
            work.rowSums.push_back(RowSum{first, end, row});
            work.stepRows[write] = row;
        }
        first = end;
    }
    Result laidOut = Status::Ok;
    for (std::size_t e = firstEntry; work.unstated && (e < work.entries.size()); ++e) {
        if (lacksARotation(work, work.readList[work.entries[e].read])) {
            laidOut = Status::NotDifferentiable;
            break;
        }
    }
    for (std::size_t p = firstProduct; p < work.products.size(); ++p) {
        ComposedProduct& product = work.products[p];
        const std::uint32_t quad = work.writeList[product.write];
        const std::uint32_t last = work.lastProducts[quad];
        if ((last != kNone) && (last >= firstProduct)) {
            laidOut = Status::ModuleRefused;
            break;
        }
        product.previous = overwrites ? kNone : last;
        work.lastProducts[quad] = static_cast<std::uint32_t>(p);
        if ((work.marks[quad] & kVariable) != 0u) {
            continue;
        }
        JacobianRow own[4];
        for (std::uint32_t k = 0u; k < 4u; ++k) {
            work.marks[quad + k] = static_cast<std::uint8_t>(work.marks[quad + k] | kMultiplied);
            own[k] = work.stepRows[work.writeIndices[quad + k]];
            if (own[k].first == kNone) {
                own[k] = JacobianRow{0u, 0u};
            }
        }
        if (product.previous == kNone) {
            for (std::uint32_t k = 0u; k < 4u; ++k) {
                work.rows[quad + k] = own[k];
            }
            continue;
        }
        product.factor = static_cast<std::uint32_t>(work.factors.size());
        work.factors.resize(addressed<JacobianRow>(std::uint64_t{work.factors.size()} + 32u), 0.0f);
        for (std::uint32_t i = 0u; i < 4u; ++i) {
            for (std::uint32_t k = 0u; k < 4u; ++k) {
                work.factorRows.push_back(own[k]);
            }
            for (std::uint32_t k = 0u; k < 4u; ++k) {
                work.factorRows.push_back(work.rows[quad + k]);
            }
        }
        JacobianRow rows[4];
        for (std::uint32_t i = 0u; i < 4u; ++i) {
            const std::uint32_t factor = product.factor + 8u * i;
            for (std::uint32_t f = factor; f < factor + 8u; ++f) {
                listColumns(work, work.factorRows[f]);
            }
            rows[i] = layOutRow(work);
            work.rowSums.push_back(RowSum{factor, factor + 8u, rows[i]});
        }
        for (std::uint32_t i = 0u; i < 4u; ++i) {
            work.rows[quad + i] = rows[i];
        }
    }
    for (std::size_t write = 0ul; (write < writeLength) && laidOut; ++write) {
        const std::uint32_t scalar = work.writeList[write];
        const std::uint32_t place = quadPlace(work, scalar);
        if ((place < 4u) && ((work.marks[scalar] & (kVariable | kMultiplied)) == 0u) && shared(work, scalar - place) &&
            !storedOver(work, scalar - place, step)) {
            laidOut = Status::NotDifferentiable;
        }
    }
    for (std::size_t write = 0ul; (write < writeLength) && laidOut; ++write) {
        const JacobianRow added = work.stepRows[write];
        const std::uint32_t scalar = work.writeList[write];
        if ((work.marks[scalar] & kMultiplied) != 0u) {
            continue;
        }
        if (added.first == kNone) {
            if (overwrites && ((work.marks[scalar] & kVariable) == 0u)) {
                work.rows[scalar] = JacobianRow{0u, 0u};
            }
            continue;
        }
        const JacobianRow held = work.rows[scalar];
        if ((held.length == 0u) || overwrites) {
            work.rows[scalar] = added;
        } else {
            const auto factor = static_cast<std::uint32_t>(work.factors.size());
            work.factors.resize(addressed<JacobianRow>(std::uint64_t{work.factors.size()} + 2u), 1.0f);
            work.factorRows.push_back(held);
            work.factorRows.push_back(added);
            listColumns(work, held);
            listColumns(work, added);
            const JacobianRow row = layOutRow(work);
            work.rowSums.push_back(RowSum{factor, factor + 2u, row});
            work.rows[scalar] = row;
        }
    }
    for (std::size_t p = firstProduct; p < work.products.size(); ++p) {
        const std::uint32_t quad = work.writeList[work.products[p].write];
        for (std::uint32_t k = 0u; k < 4u; ++k) {
            work.marks[quad + k] = static_cast<std::uint8_t>(work.marks[quad + k] & ~kMultiplied);
        }
    }
    for (std::size_t write = 0ul; overwrites && work.unstated && (write < writeLength); ++write) {
        std::uint8_t& marks = work.marks[work.writeList[write]];
        marks = static_cast<std::uint8_t>(marks & ~kUnstated);
    }
    return laidOut;
}

// The products `first` .. `end` at the rotations their step stated: each slot's quaternion after its product, r * s
// as the writers compose it, and the product's factors.
void multiplyProducts(JacobianComposition& work, std::size_t first, std::size_t end) {
    for (std::size_t p = first; p < end; ++p) {
        const ComposedProduct& product = work.products[p];
        const float* r = work.rotations.data() + 4ul * p;
        float* composed = work.composedRotations.data() + 4ul * p;
        if (product.previous == kNone) {
            std::copy(r, r + 4, composed);
            continue;
        }
        const float* s = work.composedRotations.data() + 4ul * product.previous;
        const tdm::fquat rotation{r[0], r[1], r[2], r[3]};
        const tdm::fquat found{s[0], s[1], s[2], s[3]};
        const tdm::fquat after = rotation * found;
        composed[0] = after.x;
        composed[1] = after.y;
        composed[2] = after.z;
        composed[3] = after.w;
        if (product.factor == kNone) {
            continue;
        }
        float* factors = work.factors.data() + product.factor;
        for (std::size_t j = 0ul; j < 4ul; ++j) {
            float unit[4] = {};
            unit[j] = 1.0f;
            const tdm::fquat e{unit[0], unit[1], unit[2], unit[3]};
            const tdm::fquat own = e * found;
            const tdm::fquat held = rotation * e;
            const float ownColumn[4] = {own.x, own.y, own.z, own.w};
            const float heldColumn[4] = {held.x, held.y, held.z, held.w};
            for (std::size_t i = 0ul; i < 4ul; ++i) {
                factors[8ul * i + j] = ownColumn[i];
                factors[8ul * i + 4ul + j] = heldColumn[i];
            }
        }
    }
}

// The rows of the requested space, from scalar `first`, laid out in compressed columns, the slots ascending within
// each.
void layOutColumns(JacobianComposition& work, std::uint32_t first, Slot length, std::size_t numVariables) {
    Vector<std::uint32_t>& offsets = work.columnOffsets;
    offsets.assign(numVariables + 1ul, 0u);
    for (Slot slot = 0u; slot < length; ++slot) {
        const JacobianRow row = work.rows[first + slot];
        for (std::uint32_t i = row.first; i < row.first + row.length; ++i) {
            ++offsets[work.columns[i] + 1ul];
        }
    }
    for (std::size_t column = 0ul; column < numVariables; ++column) {
        offsets[column + 1ul] += offsets[column];
    }
    work.rowIndices.resize(offsets[numVariables]);
    work.sources.resize(offsets[numVariables]);
    // Each column's offset walks to the next one's while its entries are placed, and steps back after.
    for (Slot slot = 0u; slot < length; ++slot) {
        const JacobianRow row = work.rows[first + slot];
        for (std::uint32_t i = row.first; i < row.first + row.length; ++i) {
            const std::uint32_t at = offsets[work.columns[i]]++;
            work.rowIndices[at] = slot;
            work.sources[at] = i;
        }
    }
    for (std::size_t column = numVariables; column > 0ul; --column) {
        offsets[column] = offsets[column - 1ul];
    }
    offsets[0] = 0u;
    work.numRows = length;
}

// Every row listed at the factors the steps left, in the order laid out; a factor of zero adds nothing.
void sum(JacobianComposition& work) {
    const std::uint32_t* columns = work.columns.data();
    const float* factors = work.factors.data();
    const JacobianRow* factorRows = work.factorRows.data();
    float* values = work.values.data();
    float* sums = work.sums.data();
    for (const RowSum& rowSum : work.rowSums) {
        for (std::uint32_t f = rowSum.first; f < rowSum.end; ++f) {
            const float factor = factors[f];
            if (factor == 0.0f) {
                continue;
            }
            const JacobianRow row = factorRows[f];
            for (std::uint32_t i = row.first; i < row.first + row.length; ++i) {
                sums[columns[i]] += factor * values[i];
            }
        }
        for (std::uint32_t i = rowSum.row.first; i < rowSum.row.first + rowSum.row.length; ++i) {
            values[i] = sums[columns[i]];
            sums[columns[i]] = 0.0f;
        }
    }
}

// The requested space's values into the lane's Jacobian, which takes the composition's structure where it holds
// another's.
void pack(const JacobianComposition& work, LaneJacobian* lane) {
    if (lane->generation != work.generation) {
        lane->columnOffsets.assign(work.columnOffsets.begin(), work.columnOffsets.end());
        lane->rowIndices.assign(work.rowIndices.begin(), work.rowIndices.end());
        lane->values.resize(work.sources.size());
        lane->generation = work.generation;
        lane->view = SparseJacobian{work.numRows,
                                    static_cast<std::uint32_t>(work.columnOffsets.size() - 1ul),
                                    ConstArrayView<std::uint32_t>{lane->columnOffsets},
                                    ConstArrayView<std::uint32_t>{lane->rowIndices},
                                    ConstArrayView<float>{lane->values}};
    }
    const float* values = work.values.data();
    float* stored = lane->values.data();
    std::size_t at = 0ul;
    for (const std::uint32_t source : work.sources) {
        stored[at++] = values[source];
    }
}

bool holds(const JacobianComposition& work,
           std::uint32_t lod,
           AddressSpace addressSpace,
           ConstArrayView<PersistentId> variables) {
    return work.complete && (work.lod == lod) && (work.addressSpace == addressSpace) &&
           (work.variables.size() == variables.size()) && std::equal(variables.begin(), variables.end(), work.variables.begin());
}

Result refusalOf(Result differentiated, UnitType unitType) {
    return Result{(differentiated.status == Status::NotDifferentiable) ? Status::NotDifferentiable : Status::ModuleRefused,
                  unitType};
}

}  // namespace

LocalJacobian::LocalJacobian(MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

LocalJacobian::~LocalJacobian() = default;

Result LocalJacobian::add(std::uint32_t row, std::uint32_t column, float value) {
    Impl& sink = *pImpl;
    if ((row >= sink.writeLength) || (column >= sink.readLength)) {
        return Status::ModuleRefused;
    }
    if (!sink.filling) {
        sink.composition->entries.push_back(StepEntry{row, column, 0u});
        sink.composition->stepValues.push_back(value);
        return Status::Ok;
    }
    if (sink.added == sink.expectedLength) {
        return Status::ModuleRefused;
    }
    const StepEntry& entry = sink.expected[sink.added];
    if ((entry.write != row) || (entry.read != column)) {
        return Status::ModuleRefused;
    }
    sink.factors[entry.factor] = value;
    ++sink.added;
    return Status::Ok;
}

Result LocalJacobian::multiply(std::uint32_t row, const float* rotation) {
    Impl& sink = *pImpl;
    if (rotation == nullptr) {
        return Status::NullArgument;
    }
    JacobianComposition* work = sink.composition;
    if ((work == nullptr) || (sink.writeLength < 4u) || (row >= sink.writeLength)) {
        return Status::ModuleRefused;
    }
    const std::uint32_t quad = work->writeList[row];
    if (quadPlace(*work, quad) != 0u) {
        return Status::ModuleRefused;
    }
    for (std::uint32_t k = 1u; k < 4u; ++k) {
        const std::uint32_t place = work->writeIndices[quad + k];
        if ((place >= work->writeList.size()) || (work->writeList[place] != quad + k)) {
            return Status::ModuleRefused;
        }
    }
    if (!sink.filling) {
        work->products.push_back(ComposedProduct{row, kNone, kNone});
        work->rotations.insert(work->rotations.end(), rotation, rotation + 4);
        return Status::Ok;
    }
    if ((sink.multiplied == sink.expectedProductLength) || (sink.expectedProducts[sink.multiplied].write != row)) {
        return Status::ModuleRefused;
    }
    std::copy(rotation, rotation + 4, sink.rotations + 4ul * sink.multiplied);
    ++sink.multiplied;
    return Status::Ok;
}

std::uint32_t LocalJacobian::row(AddressSpace addressSpace, Slot slot) const {
    const JacobianComposition* work = pImpl->composition;
    return (work == nullptr) ? ~std::uint32_t{0u} : placeOf(work, work->writeList, work->writeIndices, addressSpace, slot);
}

std::uint32_t LocalJacobian::column(AddressSpace addressSpace, Slot slot) const {
    const JacobianComposition* work = pImpl->composition;
    return (work == nullptr) ? ~std::uint32_t{0u} : placeOf(work, work->readList, work->readIndices, addressSpace, slot);
}

bool LocalJacobian::overwrites() const {
    return pImpl->overwrites;
}

const DerivativeOptions& LocalJacobian::options() const {
    return pImpl->options;
}

struct Differentiator::Impl {
    MemoryResource* memRes;
    DerivativeOptions options;
    const RigLogic* rig;

    Impl(MemoryResource* memRes_, const DerivativeOptions& options_) :
        memRes{memRes_},
        options{options_},
        rig{nullptr} {
    }

    // The step in flight's module asked for its chunk's entries at the lane's values, into its sink as it is set.
    Result ask(const RigInstance& instance,
               Lane lane,
               const PlanStep& record,
               bool overwrites,
               DifferentiationInstance::Impl& target) const {
        const PublishedUnit& published = rig->plan()->pImpl->units[record.unitIndex];
        LocalJacobian* local = target.locals[record.unitIndex].jacobian;
        local->pImpl->overwrites = overwrites;
        local->pImpl->writeLength = static_cast<std::uint32_t>(target.composition.writeList.size());
        local->pImpl->readLength = static_cast<std::uint32_t>(target.composition.readList.size());
        const Result differentiated = published.computeModule->differentiate(instance,
                                                                             published.unit,
                                                                             instance.pImpl->states.stateOf(record.unitIndex),
                                                                             record.chunk,
                                                                             lane,
                                                                             local);
        return differentiated ? differentiated : refusalOf(differentiated, published.compilation.unitType);
    }

    // The composition of the lane's LOD, the space and the variables: every step on the way asked for its entries at
    // the lane's values, which the composition is left filled with, and every row they sum to laid out.
    Result compose(const RigInstance& instance,
                   Lane lane,
                   std::uint32_t lod,
                   AddressSpace addressSpace,
                   ConstArrayView<PersistentId> variables,
                   DifferentiationInstance::Impl& target) const {
        const EvaluationPlan::Impl& plan = *rig->plan()->pImpl;
        const SlotTables& tables = *plan.tables;
        const ScalarBases bases{tables};
        JacobianComposition& work = target.composition;
        // A control is one column, a joint a column per slot of its Transform span.
        const Slot span = tables.slots.transformLayout.stride;
        std::size_t columnLength = 0ul;
        for (const PersistentId variable : variables) {
            columnLength += (tables.slots.slotOf(AddressSpace::Control, variable) != kInvalidSlot) ? 1ul : span;
        }
        clear(work, bases, tables.slots.transformLayout, addressed<float>(columnLength));
        std::uint32_t column = 0u;
        for (const PersistentId variable : variables) {
            const Slot control = tables.slots.slotOf(AddressSpace::Control, variable);
            if (control != kInvalidSlot) {
                seed(work, bases.of(AddressSpace::Control, control), column++);
                continue;
            }
            const Slot joint = tables.slots.jointBase(variable);
            if (joint == kInvalidSlot) {
                return Status::UnknownObject;
            }
            for (Slot s = 0u; s < span; ++s) {
                seed(work, bases.of(AddressSpace::Transform, static_cast<Slot>(joint + s)), column++);
            }
        }
        const Slot length = tables.lengths[spaceIndex(addressSpace)];
        if (plan.lists(lod)) {
            const Vector<PlanStep>& records = plan.records[lod];
            markPath(records, plan.units, bases, addressSpace, length, work);
            markFollowers(records, plan.units, bases, work);
            for (std::size_t i = 0ul; i < records.size(); ++i) {
                if ((work.stepMarks[i] & kOnPath) == 0u) {
                    continue;
                }
                const PlanStep& record = records[i];
                const PublishedUnit& published = plan.units[record.unitIndex];
                const std::size_t firstRead = work.readScalars.size();
                const std::size_t firstWrite = work.writeScalars.size();
                const PortLists writes = published.ports->writeLists(record.chunk);
                const bool scalarReads = flatten(published.ports->readLists(record.chunk), bases, &work.readScalars);
                work.readList = listFrom(work.readScalars, firstRead);
                const bool followed = (work.stepMarks[i] & kFollowed) != 0u;
                if (scalarReads && !followed && !sharesAQuad(writes, i, bases, work)) {
                    work.readScalars.resize(firstRead);
                    if (records[i].overwrites) {
                        dropStored(writes, bases, work);
                    }
                    markUnstated(writes, bases, work);
                    continue;
                }
                if (!scalarReads || !flatten(writes, bases, &work.writeScalars)) {
                    return Result{Status::NotImplemented, published.compilation.unitType};
                }
                addressed<std::uint32_t>(work.readScalars.size());
                addressed<std::uint32_t>(work.writeScalars.size());
                work.writeList = listFrom(work.writeScalars, firstWrite);
                place(work.readList, &work.readIndices);
                place(work.writeList, &work.writeIndices);
                if (readsAVariableItWrites(work) || readsAheadOfAWriter(work, i)) {
                    return Result{Status::NotDifferentiable, published.compilation.unitType};
                }
                const std::size_t firstEntry = work.entries.size();
                const std::size_t firstProduct = work.products.size();
                work.stepValues.clear();
                target.locals[record.unitIndex].jacobian->pImpl->filling = false;
                const Result asked = ask(instance, lane, record, records[i].overwrites, target);
                if (!asked) {
                    return asked;
                }
                work.composedRotations.resize(addressed<float>(work.rotations.size()));
                work.steps.push_back(ComposedStep{static_cast<std::uint32_t>(i),
                                                  static_cast<std::uint32_t>(firstRead),
                                                  static_cast<std::uint32_t>(work.readList.size()),
                                                  static_cast<std::uint32_t>(firstWrite),
                                                  static_cast<std::uint32_t>(work.writeList.size()),
                                                  static_cast<std::uint32_t>(firstEntry),
                                                  static_cast<std::uint32_t>(work.entries.size() - firstEntry),
                                                  static_cast<std::uint32_t>(firstProduct),
                                                  static_cast<std::uint32_t>(work.products.size() - firstProduct)});
                const Result laidOut = layOutStep(firstEntry, firstProduct, i, records[i].overwrites, work);
                if (!laidOut) {
                    return Result{laidOut.status, published.compilation.unitType};
                }
                multiplyProducts(work, firstProduct, work.products.size());
            }
        }
        layOutColumns(work, bases.of(addressSpace, 0u), length, columnLength);
        // The first composition of an instance is fitted to what its requests read, so one asked a single kind of
        // request keeps nothing beyond; a later one keeps what it grew to, so kinds asked in turn stop allocating.
        if (work.generation == 0u) {
            work.steps.shrink_to_fit();
            work.readScalars.shrink_to_fit();
            work.writeScalars.shrink_to_fit();
            work.entries.shrink_to_fit();
            work.stepValues.clear();
            work.stepValues.shrink_to_fit();
            work.factors.shrink_to_fit();
            work.products.shrink_to_fit();
            work.rotations.shrink_to_fit();
            work.composedRotations.shrink_to_fit();
            work.factorRows.shrink_to_fit();
            work.rowSums.shrink_to_fit();
            work.columns.shrink_to_fit();
            work.values.shrink_to_fit();
        }
        // Every lane's Jacobian is reserved here, so no request of this composition allocates after this one; a
        // lane's storage may move, and its view with it.
        for (LaneJacobian& held : target.lanes) {
            held.columnOffsets.reserve(work.columnOffsets.size());
            held.rowIndices.reserve(work.rowIndices.size());
            held.values.reserve(work.sources.size());
            if (held.generation != 0u) {
                held.view.columnOffsets = ConstArrayView<std::uint32_t>{held.columnOffsets};
                held.view.rowIndices = ConstArrayView<std::uint32_t>{held.rowIndices};
                held.view.values = ConstArrayView<float>{held.values};
            }
        }
        work.lod = lod;
        work.addressSpace = addressSpace;
        work.variables.assign(variables.begin(), variables.end());
        // Zero is a lane holding none.
        work.generation = (work.generation == ~std::uint32_t{0u}) ? 1u : (work.generation + 1u);
        work.complete = true;
        return Status::Ok;
    }

    // The kept composition's steps asked again, at the lane's values: each adds the entries it added when the
    // composition was made, in that order, or is refused.
    Result fill(const RigInstance& instance, Lane lane, DifferentiationInstance::Impl& target) const {
        const EvaluationPlan::Impl& plan = *rig->plan()->pImpl;
        JacobianComposition& work = target.composition;
        for (const ComposedStep& step : work.steps) {
            // A composition of a LOD past the plan's holds no step.
            const PlanStep& record = plan.records[work.lod][step.record];
            const PublishedUnit& published = plan.units[record.unitIndex];
            work.readList = ConstArrayView<std::uint32_t>{work.readScalars.data() + step.firstRead, step.readLength};
            work.writeList = ConstArrayView<std::uint32_t>{work.writeScalars.data() + step.firstWrite, step.writeLength};
            place(work.readList, &work.readIndices);
            place(work.writeList, &work.writeIndices);
            LocalJacobian::Impl& sink = *target.locals[record.unitIndex].jacobian->pImpl;
            sink.filling = true;
            sink.expected = work.entries.data() + step.firstEntry;
            sink.expectedLength = step.entryLength;
            sink.added = 0u;
            sink.factors = work.factors.data();
            sink.expectedProducts = work.products.data() + step.firstProduct;
            sink.expectedProductLength = step.productLength;
            sink.multiplied = 0u;
            sink.rotations = work.rotations.data() + 4ul * step.firstProduct;
            const Result asked = ask(instance, lane, record, record.overwrites, target);
            if (!asked) {
                return asked;
            }
            if ((sink.added != sink.expectedLength) || (sink.multiplied != sink.expectedProductLength)) {
                return Result{Status::ModuleRefused, published.compilation.unitType};
            }
            multiplyProducts(work, step.firstProduct, std::size_t{step.firstProduct} + step.productLength);
        }
        return Status::Ok;
    }
};

Differentiator::Differentiator(const DerivativeOptions& options, MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, memRes, options)} {
}

Differentiator::~Differentiator() = default;

Differentiator* Differentiator::create(const RigLogic& rig, const DerivativeOptions* options, MemoryResource* memRes) {
    DerivativeOptions effective = (options != nullptr) ? *options : DerivativeOptions{};
    if (effective.clampSlope != ClampSlope::Keep) {
        effective.clampSlope = ClampSlope::Zero;
    }
    if ((effective.bandEnd != BandEnd::UpperOpen) && (effective.bandEnd != BandEnd::LowerOpen)) {
        effective.bandEnd = BandEnd::Taken;
    }
    PolyAllocator<Differentiator> alloc{memRes};
    Differentiator* instance = alloc.allocateObject(1);
    new (instance) Differentiator(effective, alloc.getMemoryResource());
    instance->pImpl->rig = &rig;
    return instance;
}

void Differentiator::destroy(const Differentiator* instance) {
    if (instance == nullptr) {
        return;
    }
    auto* mutableInstance = const_cast<Differentiator*>(instance);
    PolyAllocator<Differentiator> alloc{mutableInstance->pImpl->memRes};
    alloc.deleteObject(mutableInstance);
}

Result Differentiator::rebind(DifferentiationInstance* instance) const {
    if (instance == nullptr) {
        return Status::NullArgument;
    }
    const EvaluationPlan::Impl& plan = *pImpl->rig->plan()->pImpl;
    DifferentiationInstance::Impl& target = *instance->pImpl;
    target.destroyLocals();
    target.locals.reserve(plan.units.size());
    for (const PublishedUnit& published : plan.units) {
        // A unit with no chunk is in no step: it has none.
        if (published.ports->chunks.empty()) {
            target.locals.push_back(UnitJacobian{published.computeModule, nullptr});
            continue;
        }
        LocalJacobian* jacobian = published.computeModule->createLocalJacobian(published.unit, target.memRes);
        jacobian->pImpl->options = pImpl->options;
        jacobian->pImpl->composition = &target.composition;
        target.locals.push_back(UnitJacobian{published.computeModule, jacobian});
    }
    for (LaneJacobian& lane : target.lanes) {
        lane.view = SparseJacobian{};
        lane.generation = 0u;
    }
    target.composition.complete = false;
    target.tables = plan.tables;
    target.options = pImpl->options;
    target.boundGeneration = plan.tables->generation;
    return Status::Ok;
}

Result Differentiator::differentiate(const RigInstance& instance,
                                     Lane lane,
                                     AddressSpace addressSpace,
                                     ConstArrayView<PersistentId> variables,
                                     DifferentiationInstance* out) const {
    if (out == nullptr) {
        return Status::NullArgument;
    }
    const EvaluationPlan::Impl& plan = *pImpl->rig->plan()->pImpl;
    const SlotTables& tables = *plan.tables;
    const RigInstance::Impl& source = *instance.pImpl;
    DifferentiationInstance::Impl& target = *out->pImpl;
    // The states and the LocalJacobians are indexed as the rig's units are, and the LocalJacobians carry a policy.
    if ((source.tables != &tables) || !source.current() || (target.tables != &tables) ||
        (target.boundGeneration != tables.generation) || (policyOf(target.options) != policyOf(pImpl->options))) {
        return Status::StaleGeneration;
    }
    if ((lane >= source.numLanes) || (lane >= target.numLanes)) {
        return Status::UnknownLane;
    }
    if (!isScalar(addressSpace)) {
        return Status::NotImplemented;
    }
    JacobianComposition& work = target.composition;
    const std::uint32_t lod = source.partition.lodOfLane[lane];
    if ((lod != RigInstance::inactive()) && !plan.hasPlan(lod)) {
        return Status::NotResident;
    }
    if (holds(work, lod, addressSpace, variables)) {
        const Result filled = pImpl->fill(instance, lane, target);
        if (!filled) {
            return filled;
        }
    } else {
        work.complete = false;
        const Result composed = pImpl->compose(instance, lane, lod, addressSpace, variables, target);
        if (!composed) {
            return composed;
        }
    }
    sum(work);
    pack(work, &target.lanes[lane]);
    return Status::Ok;
}

}  // namespace rl5
