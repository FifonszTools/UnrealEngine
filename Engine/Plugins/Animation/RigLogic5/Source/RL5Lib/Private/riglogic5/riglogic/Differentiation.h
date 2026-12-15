// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Differentiator.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/riglogic/Slots.h"
#include "riglogic5/types/AddressSpace.h"

#include <cstdint>

namespace rl5 {

// One entry a step of a composition adds, in the step's scalar coordinates and the order its module adds them, and
// where the composition's factors hold its value.
struct StepEntry {
    std::uint32_t write;
    std::uint32_t read;
    std::uint32_t factor;
};

// All ones stand for none: no row, no product, no factors.
constexpr std::uint32_t kNone = ~std::uint32_t{0u};

// A quaternion slot a step of a composition multiplies its rotation r into, found holding s, in the order its module
// states them. Its 32 factors are, per row of the quad, four on the step's own rows, the columns of e * s over the
// units e, then four on the rows found, the columns of r * e; a slot's first product, one of a step that stores, which
// finds nothing, and one on a variable have none.
struct ComposedProduct {
    std::uint32_t write;     // the step's row of the quad's x
    std::uint32_t previous;  // the product stated before it on the same slot, none under a step that stores
    std::uint32_t factor;    // the first of its factors
};

struct JacobianComposition;

// Defined here so the Differentiator, a friend, sets the step in flight without accessors in the public header.
struct LocalJacobian::Impl {
    MemoryResource* memRes;
    DerivativeOptions options;
    // Its instance's, whose step in flight `row` and `column` look a slot up in and whose entries the step's are
    // appended to while it is composed.
    JacobianComposition* composition;
    std::uint32_t writeLength;  // scalars of the write list of the step being differentiated  [310]
    std::uint32_t readLength;   // scalars of its read list                                    [62]
    // While a kept composition is filled (`filling`): the entries the step added when it was composed, which it adds
    // again in that order, how many of them it has added and the composition's factors, where their values go.
    bool filling;
    bool overwrites;  // the step being differentiated stores its slots outright: the plan's `overwrites` of it
    const StepEntry* expected;
    std::uint32_t expectedLength;
    std::uint32_t added;
    float* factors;
    // And the quads it stated, which it states again in that order, with where their rotations go.
    const ComposedProduct* expectedProducts;
    std::uint32_t expectedProductLength;
    std::uint32_t multiplied;
    float* rotations;

    explicit Impl(MemoryResource* memRes_) :
        memRes{memRes_},
        options{},
        composition{nullptr},
        writeLength{},
        readLength{},
        filling{false},
        overwrites{false},
        expected{nullptr},
        expectedLength{},
        added{},
        factors{nullptr},
        expectedProducts{nullptr},
        expectedProductLength{},
        multiplied{},
        rotations{nullptr} {
    }
};

// A unit's LocalJacobian in one instance, with the module that alone can destroy it.
struct UnitJacobian {
    const ComputeModule* computeModule;
    LocalJacobian* jacobian;
};

// One lane's Jacobian of its last answered request: the storage `view` reads, its offsets and indices those of the
// composition of that `generation`, zero for none.
struct LaneJacobian {
    Vector<std::uint32_t> columnOffsets;
    Vector<std::uint32_t> rowIndices;
    Vector<float> values;
    SparseJacobian view;
    std::uint32_t generation;

    explicit LaneJacobian(MemoryResource* memRes) :
        columnOffsets{memRes},
        rowIndices{memRes},
        values{memRes},
        view{},
        generation{} {
    }
};

// A scalar's row of the Jacobian being composed: a span of the composition's `columns` and `values`, an entry per
// variable the scalar follows by the entries the steps add, whatever their values.
struct JacobianRow {
    std::uint32_t first;
    std::uint32_t length;
};

// A step of a composition: its lists in `readScalars` and `writeScalars`, its entries in `entries` and the quads it
// multiplies into in `products`.
struct ComposedStep {
    std::uint32_t record;  // its PlanStep in the LOD's plan
    std::uint32_t firstRead;
    std::uint32_t readLength;
    std::uint32_t firstWrite;
    std::uint32_t writeLength;
    std::uint32_t firstEntry;
    std::uint32_t entryLength;
    std::uint32_t firstProduct;
    std::uint32_t productLength;
};

// A row listed: the factors `first .. end`, each times the row `factorRows` holds for it, into `row`.
struct RowSum {
    std::uint32_t first;
    std::uint32_t end;
    JacobianRow row;
};

// A scalar's marks in a composition.
// The requested space reads it as the steps marked so far, latest first, found it: through them or as its own slot.
constexpr std::uint8_t kReachesOutputs = 1u;
constexpr std::uint8_t kVariable = 2u;
constexpr std::uint8_t kFollowsVariables = 4u;  // a variable, or written by a step that reads one that does, by the ports
constexpr std::uint8_t kMultiplied = 8u;        // of a quad the step in flight multiplies into
// Of a quad a step that was not asked multiplied into, no step having stored the quad since.
constexpr std::uint8_t kUnstated = 16u;

// A step's marks in a composition.
constexpr std::uint8_t kOnPath = 1u;    // some write of it reaches the requested space
constexpr std::uint8_t kFollowed = 2u;  // some read of it followed the variables as the step ran, by the ports

// The composition of one (LOD, space, variables): composed by the first request of them, which asks every step on
// the way for its entries and lays out every row they sum to, and filled by each request after it, which asks for
// the entries' values alone. A scalar is a slot of a scalar space, the spaces end to end.
struct JacobianComposition {
    bool complete;  // what follows is whole, of the request named here
    bool unstated;  // while composing: some scalar is marked kUnstated; beside `complete` it takes no byte of its own
    std::uint32_t lod;
    AddressSpace addressSpace;
    Vector<PersistentId> variables;
    std::uint32_t generation;  // advances with each composition, by which a lane tells whose structure it holds  [3]

    Vector<ComposedStep> steps;          // the steps asked, in plan order
    Vector<std::uint32_t> readScalars;   // their read lists, flattened, end to end                [17 42 5 / 42 6]
    Vector<std::uint32_t> writeScalars;  // their write lists                                      [1210 1211 / 77]
    Vector<StepEntry> entries;           // their entries as added, end to end                     [{0, 2, 1} {0, 0, 0}]
    Vector<float> stepValues;            // the step in flight's values as added, while it is composed  [0.5 0 2]
    Vector<float> factors;               // per entry, a step's grouped by write: its value; two ones per row two writers add;
                                         // a product's
    Vector<ComposedProduct> products;    // the quads the steps multiply into, as stated, end to end
    Vector<float> rotations;             // per product: the rotation stated, x y z w               [0 0.38 0 0.92]
    Vector<float> composedRotations;     // per product: the slot's quaternion after it
    Vector<JacobianRow> factorRows;      // per factor: the row it multiplies, its read's as its step finds it
    Vector<RowSum> rowSums;              // the rows listed, in the order they are
    Vector<std::uint32_t> columns;       // per row entry: its variable                            [0 / 0 3 7]
    Vector<float> values;                // per row entry: d(scalar)/d(variable)                   [1 / 0.5 2 -1]
    Vector<float> sums;                  // per variable: the row being listed, zero between rows
    // The requested space's rows in compressed columns, the structure every lane's Jacobian of this composition has,
    // and per stored entry the one of `values` it is.
    Vector<std::uint32_t> columnOffsets;
    Vector<std::uint32_t> rowIndices;
    Vector<std::uint32_t> sources;
    std::uint32_t numRows;

    Vector<JacobianRow> rows;      // per scalar, while composing: its row as the steps so far left it  [{0, 1} {1, 0} {1, 3}]
    Vector<JacobianRow> stepRows;  // per write of the step in flight: the row its entries sum to, none where it added none
    Vector<std::uint32_t> lastProducts;  // per scalar, while composing: the latest product on the quad whose x it is
    Vector<std::uint8_t> writers;        // per scalar of a quad: the steps writing it from the last storing it on, two for more
    Vector<std::uint32_t> lastStoring;   // per scalar of a quad: the last step of the LOD storing it, none where none does
    // A quaternion rig's joint span and the first slot of its rotation in it, the Transform space being the joints'
    // spans end to end; a span of zero under Euler rotation, where no slot is multiplied into.
    std::uint32_t quadStride;
    std::uint32_t quadOffset;
    Vector<std::uint8_t> marks;         // per scalar                                             [kVariable 0 kReachesOutputs]
    Vector<std::uint8_t> stepMarks;     // per step of the lane's LOD
    Vector<std::uint32_t> lastWriters;  // per scalar: the last step of the lane's LOD writing it, none where no step does
    ConstArrayView<std::uint32_t> readList;   // the step in flight's read list, a span of `readScalars`
    ConstArrayView<std::uint32_t> writeList;  // its write list
    // Per address space, and one past the last: its first scalar; all zero, every space empty, before a request.
    Vector<std::uint32_t> firstScalars;  //                                                        [0 263 8093 ..]
    // Per scalar: its index in the read list, in the write list, where that list holds the scalar there; a scalar of
    // neither holds what an earlier step left, which the list itself tells apart.
    Vector<std::uint32_t> readIndices;    //                                                        [2 0 0 1]
    Vector<std::uint32_t> writeIndices;   //                                                        [0 0 1 0]
    Vector<std::uint32_t> factorOffsets;  // per write of the step: one past its last factor
    Vector<std::uint32_t> listed;         // the variables the row being laid out holds
    Vector<std::uint8_t> isListed;        // per variable: listed in `listed`

    explicit JacobianComposition(MemoryResource* memRes) :
        complete{false},
        unstated{false},
        lod{},
        addressSpace{},
        variables{memRes},
        generation{},
        steps{memRes},
        readScalars{memRes},
        writeScalars{memRes},
        entries{memRes},
        stepValues{memRes},
        factors{memRes},
        products{memRes},
        rotations{memRes},
        composedRotations{memRes},
        factorRows{memRes},
        rowSums{memRes},
        columns{memRes},
        values{memRes},
        sums{memRes},
        columnOffsets{memRes},
        rowIndices{memRes},
        sources{memRes},
        numRows{},
        rows{memRes},
        stepRows{memRes},
        lastProducts{memRes},
        writers{memRes},
        lastStoring{memRes},
        quadStride{},
        quadOffset{},
        marks{memRes},
        stepMarks{memRes},
        lastWriters{memRes},
        readList{},
        writeList{},
        firstScalars{kNumAddressSpaces + 1ul, 0u, memRes},
        readIndices{memRes},
        writeIndices{memRes},
        factorOffsets{memRes},
        listed{memRes},
        isListed{memRes} {
    }
};

struct DifferentiationInstance::Impl {
    MemoryResource* memRes;
    Lane numLanes;
    Generation boundGeneration;   // the rig generation it rebound at; a request under another is refused  [12]
    const SlotTables* tables;     // the rig's it rebound against                                           [&rig.pImpl->tables]
    DerivativeOptions options;    // the policy its LocalJacobians carry, the Differentiator's that rebound it
    Vector<UnitJacobian> locals;  // per published unit, in the rig's order  [{&joints, jacobian} {&psd, jacobian}]
    Vector<LaneJacobian> lanes;
    JacobianComposition composition;
    SparseJacobian empty;

    Impl(MemoryResource* memRes_, Lane numLanes_, Generation generation_) :
        memRes{memRes_},
        numLanes{numLanes_},
        boundGeneration{generation_},
        tables{nullptr},
        options{},
        locals{memRes_},
        lanes{memRes_},
        composition{memRes_},
        empty{} {
        lanes.reserve(lengthOf<LaneJacobian>(numLanes));
        for (Lane lane = 0u; lane < numLanes; ++lane) {
            lanes.emplace_back(memRes);
        }
    }

    ~Impl() {
        destroyLocals();
    }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    void destroyLocals() {
        for (const UnitJacobian& local : locals) {
            if (local.jacobian != nullptr) {
                local.computeModule->destroyLocalJacobian(local.jacobian, memRes);
            }
        }
        locals.clear();
    }
};

}  // namespace rl5
