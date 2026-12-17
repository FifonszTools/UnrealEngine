// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ml/MLKernels.h"
#include "riglogic5/modules/ml/MLSource.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/EulerConvention.h"

#include <dna3/Types.h>
#include <n2io/TypeDefs.h>
#include <tdm/TDM.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace rl5 {

// One node of a chunk's graph, what the evaluate loop switches on. The span is its rows of the calling
// thread's part of the work buffer, one per output row and, for a Network, its two ping-pong halves;
// a scatter has none. A folded Gather's slots are its consumer's `inputSlots`; the Gather is then no
// operation of the chunk. An import, a coarser unit's operation the unit reads, is a record before every
// chunk's operations that no chunk runs: `write` its producer's Intermediate slots, `width` the rows read.
// A Gather listing a null input, whose row holds 0.0, is several records back to back. The first holds the span,
// every row of the Gather, its slots `width` long at `first`, and gathers the `numRows` rows ahead of the first null.
// Each later one holds no span and fills rows of the first one's: `buffer` the first of them, `width` how many.
// A Network fed fewer rows than its first layer reads stands behind a WeightedSum of no term that holds no span
// and clears, on every evaluate, the input rows nothing feeds: `buffer` the first of them, `width` how many. Its
// layers write its input half, so such a row reads zero only where it is cleared ahead of the first layer.
struct MLOperation {
    dna3::MLOperationType kind;  //                                                                                      [Network]
    bool inPlace;                // a Network reading its one producer's rows where they live, no copy into its
                                 // span                                                                              [true]
    Slot write;                  // the first of the consecutive Intermediate slots its first `numWrites` output
                                 // rows live in (a Network's padded rows): a Network's or WeightedSum's of a unit
                                 // above 0, an import's; kInvalidSlot without, its rows then in its span          [12]
    std::uint32_t buffer;        // (address) first row of its span in a thread's part of the work buffer, its
                                 // item's rows from row 0                                                           [64]
    std::uint32_t width;         // rows a consumer reads of the span; a Network's every row where they live in
                                 // Intermediate, else the highest its unit's consumers read, its last layer walked
                                 // to the block holding the last of them                                             [4]
    std::uint32_t masks;         // (address) its Mask slots in `maskSlots`, `numMasks` of them                      [0]
    std::uint32_t numMasks;      //                                                                                   [1]
    std::uint32_t dependencies;  // (address) its producers in `dependencySpans`, `numDependencies` of them           [2]
    std::uint32_t numDependencies;  //                                                                                   [2]
    std::uint32_t first;            // (address) its kind's rows, `numRows` of them (`gatherSlots`, `sumWeights`,
                                    // `controlRows`); a Network's index in `networks`, a TransformScatter's in
                                    // `transformScatters`                                                               [3]
    std::uint32_t numRows;          //                                                                                   [2]
    std::uint32_t inputSlots;       // (address) its folded Gather's slots in `gatherSlots`, `numInputs` of them     [0]
    std::uint32_t numInputs;        //                                                                                   [2]
    std::uint32_t numWrites;        //                                                                                   [4]
};

static_assert((sizeof(MLOperation) == 48ul) && (alignof(MLOperation) == 4ul),
              "an MLOperation is laid in a unit's block as it is");

// The later records behind `head`, a Gather's first: those of its rows past `numRows`. None behind any other record.
// Precondition: the tables hold `ml::bounded`, as a compile's do.
inline std::uint32_t laterRecords(const MLOperation* head) {
    std::uint32_t records = 0u;
    if (head->kind == dna3::MLOperationType::Gather) {
        for (std::uint32_t rows = head->numRows; rows < head->width; rows += head[records].width) {
            ++records;
        }
    }
    return records;
}

// The input rows of `network`, a Network's record, that its folded Gather and its producers in `tables` do not feed:
// none where it reads its one producer in place.
template<typename Tables>
std::uint32_t unfedRows(const MLOperation& network, const Tables& tables) {
    std::uint32_t fed = network.numInputs;
    for (std::uint32_t d = 0u; d < network.numDependencies; ++d) {
        fed += tables.operations[tables.dependencySpans[network.dependencies + d]].width;
    }
    const std::uint32_t inputs = tables.networks[network.first].inputs;
    return (network.inPlace || (fed >= inputs)) ? 0u : inputs - fed;
}

// Whether the record at `index` of `tables` is a Network's clearing record.
template<typename Tables>
bool clearsUnfedRows(const Tables& tables, std::uint32_t index) {
    if (index + 1u >= tables.operations.size()) {
        return false;
    }
    const MLOperation& next = tables.operations[index + 1u];
    return (next.kind == dna3::MLOperationType::Network) && (unfedRows(next, tables) != 0u);
}

// One declared chunk of the unit, serving every LOD of it: the Prepare chunk, which lists the lanes at a LOD and holds no
// operation, or behind it an item, a component of the dependency graph, in evaluation order. The chunks
// stand back to back in `operations`, so a span of them is one range of operations and evaluates as one chunk;
// every item's spans start at row 0 of the work buffer, which a thread has to itself.
struct MLChunk {
    std::uint32_t first;          // (address) its operations in `operations`, `numOperations` of them   [0]
    std::uint32_t numOperations;  //                                                             [6]
};

static_assert((sizeof(MLChunk) == 8ul) && (alignof(MLChunk) == 4ul), "an MLChunk is laid in a unit's block as it is");

// The block layout's row counts: a full block of `kFullBlock` rows (the table's TF256, or two TF128 where that
// is no 8-lane vector) and a half block of `kHalfBlock` (its TF128); a layer's weights and biases start at a `kFullBlock`
// boundary of the network's values, so the full-block loads are aligned.
constexpr std::uint32_t kFullBlock = 8u;
constexpr std::uint32_t kHalfBlock = 4u;

// Floats per operation span boundary: one cache line. A span rounded up to it is at most that many
// times its floats, which MLValidator bounds unrounded.
constexpr std::uint32_t kSpanAlignment = static_cast<std::uint32_t>(cacheLineAlignment / sizeof(float));

// One layer in the kernels' block layout: rows are the outputs, full blocks up to the last full one
// and half blocks after it (a remainder of 5 to 7 rows filling a full block), each block
// column-major over the inputs; the biases follow the weights, one per padded row.
struct MLLayer {
    std::uint32_t weights;                      // (address) its weights in the network's `values`                        [0]
    std::uint32_t biases;                       // (address) its biases there, `paddedOutputs` of them                   [192]
    std::uint32_t inputs;                       // columns                                                                [16]
    std::uint32_t outputs;                      // rows                                                                   [10]
    std::uint32_t paddedOutputs;                // rows padded to the half block                                          [12]
    std::uint32_t params;                       // (address) its activation parameters in the unit's `activationParams`   [0]
    dna3::MLActivationFunctionType activation;  // [LeakyReLU]
    std::uint8_t reserved[3];                   // [0 0 0]
};

static_assert((sizeof(MLLayer) == 28ul) && (alignof(MLLayer) == 4ul), "an MLLayer is laid in a unit's block as it is");

namespace ml {

// Whether the kernels' switches run the function.
inline bool writesRows(dna3::MLActivationFunctionType function) {
    switch (function) {
    case dna3::MLActivationFunctionType::Linear:
    case dna3::MLActivationFunctionType::ReLU:
    case dna3::MLActivationFunctionType::LeakyReLU:
    case dna3::MLActivationFunctionType::Tanh:
    case dna3::MLActivationFunctionType::Sigmoid:
        return true;
    case dna3::MLActivationFunctionType::Invalid:
        break;
    }
    return false;
}

}  // namespace ml

// One cache line of a unit's network values, of its value type: a network's values start a line, so the kernels'
// full-block loads are aligned.
struct alignas(cacheLineAlignment) MLValueLine {
    unsigned char bytes[cacheLineAlignment];
};

static_assert((sizeof(MLValueLine) == cacheLineAlignment) && (alignof(MLValueLine) == cacheLineAlignment),
              "an MLValueLine is one cache line, so a network's values start one");

namespace ml {

// A record of a unit's tables with every member zero, its `reserved` ones included, for its fields to be set. A
// block's records hold no padding, each gap spelled as a `reserved` member: a copy need not carry padding bytes, so
// two compiles lay a block byte for byte alike only where every byte is a member's.
template<typename T>
T zeroed() {
    static_assert(std::is_trivially_copyable<T>::value, "a block's records are their bytes as they are");
    T record;
    std::memset(static_cast<void*>(&record), 0, sizeof(T));
    return record;
}

}  // namespace ml

// A network packed for the kernels. The layers ping-pong between the two halves of its span, `half`
// rows each; an input gathered or copied goes in at `inputOffset`, the half the layer count makes land
// the last output at row 0.
struct MLNetwork {
    std::uint32_t values;       // (address) its first line in the unit's `values`: every layer's weights then biases
                                // in the block layout                                                       [0]
    std::uint32_t numValues;    // of the unit's value type                                                  [208]
    std::uint32_t layers;       // (address) its layers in the unit's `layers`, `numLayers` of them       [0]
    std::uint32_t numLayers;    //                                                                          [2]
    std::uint32_t inputs;       //                                                                          [2]
    std::uint32_t outputs;      //                                                                          [4]
    std::uint32_t half;         // rows of one half, the widest padded layer                                [4]
    std::uint32_t inputOffset;  // row a gathered input goes in at: `half` for an odd layer count, else 0  [0]
};

static_assert((sizeof(MLNetwork) == 32ul) && (alignof(MLNetwork) == 4ul), "an MLNetwork is laid in a unit's block as it is");

// A control output: `slot += output`, or `+= defaultValue` where the operation's mask weight is zero.
struct MLControlRow {
    Slot slot;               // (address) the Control slot                     [17]
    std::uint16_t reserved;  //                                              [0]
    std::uint32_t source;    // (address) the row of the network's outputs    [0]
    float defaultValue;      //                                                [0.5]
};

static_assert((sizeof(MLControlRow) == 12ul) && (alignof(MLControlRow) == 4ul),
              "an MLControlRow is laid in a unit's block as it is");

// A translation, scale or same-convention Euler output: `slot += factor * output`, the slot's axis and the
// factor's sign relabeled by the change of basis, its magnitude the output's measure in the rig's (one for
// a scale).
struct MLAdditiveRow {
    Slot slot;               // (address) the Transform slot                   [203]
    std::uint16_t reserved;  //                                              [0]
    std::uint32_t source;    // (address) the row of the network's outputs    [2]
    float factor;            //                                                [-0.01]
};

static_assert((sizeof(MLAdditiveRow) == 12ul) && (alignof(MLAdditiveRow) == 4ul),
              "an MLAdditiveRow is laid in a unit's block as it is");

// One joint's rotation from an operation: the model's components (-1 absent, read as the identity's),
// written as the rig's family from `slot`, the joint's first rotation slot.
struct MLRotationGroup {
    Slot slot;                // (address) the joint's first rotation slot              [206]
    bool quaternion;          // the model's components are a quaternion, else Euler    [true]
    std::uint8_t reserved;    //                                                        [0]
    std::int32_t sources[4];  // (address) the rows of x, y, z, w; -1 absent            [0 1 2 3]
};

static_assert((sizeof(MLRotationGroup) == 20ul) && (alignof(MLRotationGroup) == 4ul),
              "an MLRotationGroup is laid in a unit's block as it is");

// One transform scatter's convention beside its rows. `convert` when the operation's convention
// differs from the rig's: translation and scale rows were relabeled at compile, a quaternion's vector
// part is remapped per frame, Euler angles remapped where the rig's sequence is the operation's
// remapped one (`remap`) and re-expressed through the full conversion otherwise. Its Euler rows are numbers
// of the operation's rotation measure whatever the rig's (`degrees`). `flushBefore` when this
// scatter's convention is not that of an earlier scatter of the chunk whose groups the lane's
// MLRotationBlock may still hold: set over every group since the last flagged scatter, whatever the
// block's size and whether a mask weight skips a scatter in between, so a block written before its
// flagged point (full, or at a kind change) only ever writes sooner. A joint's rotation has one ML
// writer on validated data, so no held group names a joint this scatter rotates. The convention is held in fixed-width scalars,
// the same bytes on every platform and whatever tdm's types: `ml::basisMapOf`, `ml::sequenceOf` and `ml::signsOf` read it as
// tdm's, `ml::setConvention` writes it.
struct MLTransformScatter {
    std::uint32_t additive;          // (address) its rows in `additiveRows`, `numAdditives` of them         [0]
    std::uint32_t numAdditives;      //                                                                        [3]
    std::uint32_t rotations;         // (address) its groups in `rotationGroups`, `numRotations` of them      [0]
    std::uint32_t numRotations;      //                                                                         [1]
    std::uint32_t numQuaternions;    // the first of its groups are the quaternion records, the Euler ones follow [1]
    float changeOfBasis[3][3];       // [row][column] of the map as a matrix, what the full conversion conjugates by
                                     //                                                       [0 1 0; 0 0 -1; 1 0 0]
    bool flushBefore;                // the held block is written before this scatter's rows; set only where a group
                                     // is held: behind a scatter holding groups, none flagged between          [false]
    bool convert;                    //                                                                        [true]
    bool remap;                      //                                                                        [false]
    bool degrees;                    //                                                                        [true]
    std::uint8_t targetAxis[3];      // the operation's axes into the rig's, tdm::basis_map's fields   [1 2 0]
    std::int8_t axisSigns[3];        // each a tdm::sign                                               [1 -1 1]
    std::int8_t determinant;         //                                                                [-1]
    std::int8_t rotationSigns[3];    //                                                                [-1 1 -1]
    std::int8_t quaternionSigns[3];  //                                                              [-1 1 -1]
    std::uint8_t sequence;           // the operation's tdm::rot_seq                                   [xyz]
    std::int8_t signs[3];            // the operation's tdm::rot_sign, each a tdm::sign                [1 1 1]
    std::uint8_t reserved[3];        //                                                                [0 0 0]
};

static_assert((sizeof(MLTransformScatter) == 80ul) && (alignof(MLTransformScatter) == 4ul),
              "an MLTransformScatter is laid in a unit's block as it is, its fields' 80 bytes with no padding between");

namespace ml {

inline tdm::basis_map basisMapOf(const MLTransformScatter& scatter) {
    tdm::basis_map map;
    map.determinant = static_cast<tdm::sign>(scatter.determinant);
    for (tdm::dim_t u = 0u; u < 3u; ++u) {
        map.target_axis[u] = static_cast<tdm::dim_t>(scatter.targetAxis[u]);
        map.axis_signs[u] = static_cast<tdm::sign>(scatter.axisSigns[u]);
        map.rotation_signs[u] = static_cast<tdm::sign>(scatter.rotationSigns[u]);
        map.quaternion_signs[u] = static_cast<tdm::sign>(scatter.quaternionSigns[u]);
    }
    return map;
}

inline tdm::rot_seq sequenceOf(const MLTransformScatter& scatter) {
    return static_cast<tdm::rot_seq>(scatter.sequence);
}

inline tdm::rot_sign signsOf(const MLTransformScatter& scatter) {
    return tdm::rot_sign{static_cast<tdm::sign>(scatter.signs[0]),
                         static_cast<tdm::sign>(scatter.signs[1]),
                         static_cast<tdm::sign>(scatter.signs[2])};
}

// Precondition: `map` and `sequence` are tdm's (axes below 3, each sign -1, 0 or 1, a sequence of rot_seq).
inline void setConvention(const tdm::basis_map& map,
                          const tdm::fmat3& changeOfBasis,
                          tdm::rot_seq sequence,
                          const tdm::rot_sign& signs,
                          MLTransformScatter* scatter) {
    scatter->determinant = static_cast<std::int8_t>(map.determinant);
    for (tdm::dim_t u = 0u; u < 3u; ++u) {
        scatter->targetAxis[u] = static_cast<std::uint8_t>(map.target_axis[u]);
        scatter->axisSigns[u] = static_cast<std::int8_t>(map.axis_signs[u]);
        scatter->rotationSigns[u] = static_cast<std::int8_t>(map.rotation_signs[u]);
        scatter->quaternionSigns[u] = static_cast<std::int8_t>(map.quaternion_signs[u]);
        for (tdm::dim_t column = 0u; column < 3u; ++column) {
            scatter->changeOfBasis[u][column] = changeOfBasis(u, column);
        }
    }
    scatter->sequence = static_cast<std::uint8_t>(sequence);
    scatter->signs[0] = static_cast<std::int8_t>(signs.x);
    scatter->signs[1] = static_cast<std::int8_t>(signs.y);
    scatter->signs[2] = static_cast<std::int8_t>(signs.z);
}

}  // namespace ml

// Each component starts a 32-byte boundary of its own, so the block's tail is padded to it by design (C4324).
#ifdef _MSC_VER
    #pragma warning(push)
    #pragma warning(disable : 4324)
#endif
// One lane's rotation groups gathered and not yet written, what the one-lane path fills across the
// transform scatters of a chunk `MLKernels::rotationBlockWidth` groups at a time (the table's TF256's
// lanes, `kFullBlock` at most) and writes when full,
// before a scatter flagged `flushBefore`, when the next group's kind differs, and at the end of a span of
// chunks: the components as the model's rows read when the group was filled (a quaternion's absent component
// the identity's), each target the joint's first rotation slot at the lane, the kind and the convention
// of the scatter whose groups it holds (every held group's, by the flag). One per thread and lane in
// the instance's state: dispatches of one unit may run at once, each under a thread of its own.
struct MLRotationBlock {
    alignas(32) float x[kFullBlock];    //                                                       [0.1 0 ..]
    alignas(32) float y[kFullBlock];    //                                                       [0.2 0 ..]
    alignas(32) float z[kFullBlock];    //                                                       [0 0 ..]
    alignas(32) float w[kFullBlock];    //                                                       [0.97 1 ..]
    float* targets[kFullBlock];         // per held group: its joint's first rotation slot at the lane  [&transforms[206] ..]
    const MLTransformScatter* scatter;  // the convention the held groups are written under; null when none [&scatters[2]]
    std::uint32_t filled;               // held groups, the first `filled` entries                          [1]
    bool quaternion;                    // the held groups' kind                                            [true]

    MLRotationBlock() :
        targets{},
        scatter{nullptr},
        filled{0u},
        quaternion{true} {
        for (std::size_t i = 0ul; i < kFullBlock; ++i) {
            x[i] = 0.0f;
            y[i] = 0.0f;
            z[i] = 0.0f;
            w[i] = 1.0f;
        }
    }
};
#ifdef _MSC_VER
    #pragma warning(pop)
#endif

// An ML unit's tables as its compile appends them, before they are laid in the unit's block; of the networks' values
// only their length: layValues writes them into the block itself.
struct MLTableVectors {
    std::size_t valuesLength;  // lines, every network's back to back
    Vector<MLTransformScatter> transformScatters;
    Vector<MLOperation> operations;
    Vector<MLChunk> chunks;
    Vector<std::uint32_t> dependencySpans;
    Vector<float> sumWeights;
    Vector<MLControlRow> controlRows;
    Vector<MLAdditiveRow> additiveRows;
    Vector<MLRotationGroup> rotationGroups;
    Vector<MLNetwork> networks;
    Vector<MLLayer> layers;
    Vector<float> activationParams;
    Vector<Slot> maskSlots;
    Vector<Slot> gatherSlots;

    explicit MLTableVectors(MemoryResource* memRes);
};

// An ML unit's tables, in the order of its block.
struct MLCompiledTables {
    struct Lengths {
        std::uint32_t values;  // lines
        MLOperationUnit::Lengths produced;
        std::uint32_t transformScatters;
        std::uint32_t operations;
        std::uint32_t chunks;
        std::uint32_t dependencySpans;
        std::uint32_t sumWeights;
        std::uint32_t controlRows;
        std::uint32_t additiveRows;
        std::uint32_t rotationGroups;
        std::uint32_t networks;
        std::uint32_t layers;
        std::uint32_t activationParams;
        std::uint32_t maskSlots;
        std::uint32_t gatherSlots;
    };

    static MLCompiledTables layOut(const Lengths& lengths, BlockLayout* layout);

    ArrayView<MLValueLine> values;                    // every network's
    MLOperationUnit produced;                         // where the unit keeps: the operations as a finer compile and a
                                                      // finer reserve read them
    ArrayView<MLTransformScatter> transformScatters;  // one per TransformScatter operation
    ArrayView<MLOperation> operations;                // the imports' records, then every chunk's operations
    ArrayView<MLChunk> chunks;                        // the Prepare chunk, then one per item
    ArrayView<std::uint32_t> dependencySpans;         // per dependency: the producer's index in `operations`  [0 0 1 2]
    ArrayView<float> sumWeights;                      // per WeightedSum term: its weight                      [0.5 2.0]
    ArrayView<MLControlRow> controlRows;              // every ControlScatter's rows, each scatter's consecutive
    ArrayView<MLAdditiveRow> additiveRows;            // every TransformScatter's, each scatter's consecutive
    ArrayView<MLRotationGroup> rotationGroups;        // every TransformScatter's, each scatter's consecutive
    ArrayView<MLNetwork> networks;                    // one per Network operation
    ArrayView<MLLayer> layers;                        // every network's, each network's consecutive
    ArrayView<float> activationParams;                // every layer's, one zero for a layer authored without  [0.3 0]
    ArrayView<Slot> maskSlots;                        // per mask: a Mask slot                                 [3 4]
    ArrayView<Slot> gatherSlots;  // per gathered row: a Control slot, kInvalidSlot for a null input             [0 1 2]
};

static_assert((sizeof(MLCompiledTables::Lengths) == cacheLineAlignment) && (alignof(MLCompiledTables::Lengths) == 4ul),
              "Lengths fill the line the values start behind");

namespace ml {

// Whether every index the kernels, unfedRows, clearsUnfedRows, chunkSize and laterRecords form from `tables`, a block copied
// from bytes no compile vouches for, lies inside them, each sum in 64 bits: the chunks back to back from the imports'
// end to the last operation, the first of no operation; per operation its type's rows, masks, dependencies (each an
// earlier record) and folded Gather inside their lists, the rows it writes inside its Intermediate slots, a Gather's
// later records inside its chunk and the slots a gather reads none a null input's; per network its layers laid as
// packNetwork lays them, its values back to back with the network before it in lines of `valueType`; per transform
// scatter its rows and groups back to back, every field one its kernels read; per row read off a producer a row below
// the producer's width; every flag byte 0 or 1, every reserved byte 0; of the kept block the Gathers' lists inside `produced`'s,
// every region a slot; the masks, dependencies, gathered slots, sum weights, control rows, layers, additive rows and rotation
// groups each ending where the last span a record names in it ends (a Gather head's its width), as a compile appends them: a
// longer list holds entries no record reads. Every mask, control row, additive row and rotation group names a slot, a group
// `rotationSpan` of them below kInvalidSlot; the rest of each slot is the ports' to bound. Per record the Intermediate rows
// bakeWrite lays, `write` kInvalidSlot exactly where it lays none; per import `width` rows of its Intermediate slots; a Gather's
// later records bakeGather's; every producer a record of its own chunk or an import, none a clearing record; every Network fed
// fewer rows than its first layer reads behind the clearing record bakeChunk lays; the kept block's records those readOperations
// lays. Spans past the rows a compile packs under MLValidator's ceiling are refused. `memRes`, never null, holds a byte a
// record, marking those no producer may be, in one allocation a call: the records do not say in place whether an earlier
// one owns rows of its own, and a walk back to its first record per dependency is quadratic again.
struct Bounds {
    bool bounded;
    std::uint32_t bufferSize;  // the rows of the work buffer the spans reach, the compile's where it laid the tables;
                               // 0 where refused, and for a unit of no span
};

Bounds bounded(const MLCompiledTables& tables, FloatingPointType valueType, Slot rotationSpan, MemoryResource* memRes);

// Whether `networks` take lines of `valueType` back to back from the first and end inside the `numLines` a unit holds:
// lines past theirs are ones no network reads, as a cook in that type may hold them.
bool networkLinesInside(ConstArrayView<MLNetwork> networks, FloatingPointType valueType, std::size_t numLines);

// Whether `scatter` is laid joint-major, what MLKernels::scatterJoints writes: the rig's rotation spans a quaternion's
// four slots, every group a quaternion record of four consecutive sources s .. s + 3 with s at least 3, its three
// additive rows the scatter's rows 3g .. 3g + 2 in group order at slots t - 3 .. t - 1 (t the group's slot) and sources
// s - 3 .. s - 1, the three factors every group's, at least one group. So every row and slot the kernel reads untested,
// rows s - 3 .. s + 3 and slots t - 3 .. t + 3, is one a row or a group of the scatter names. Read from the records
// alone, so a compile and a block copied to a unit decide alike. Precondition: `bounded` holds for `tables` at
// `rotationSpan`.
bool jointMajor(const MLTransformScatter& scatter, const MLCompiledTables& tables, Slot rotationSpan);

// A chunk's ChunkConfig::size: the multiply-adds of its Networks' layers, saturated. Read from the records alone, so
// a compile and a block copied to a unit state the same size. Precondition: `bounded` holds for the records' tables.
std::uint32_t chunkSize(const MLChunk& chunk,
                        ConstArrayView<MLOperation> operations,
                        ConstArrayView<MLNetwork> networks,
                        ConstArrayView<MLLayer> layers);

}  // namespace ml

// One DNA3 operation unit's ML graph, its chunks active at every LOD its chunk's set holds: their operations stand
// consecutive in `operations` and run in the calling thread's part of the work buffer.
// Two writers of one Transform attribute accumulate in step order as RigLogic 4 sums its pairings
// (RigLogic 4 applies only a joint's first rotation pairing; here every one composes). RigLogic 4's
// pairings read quaternion data even for an Euler model; here a model's Euler rows add into an Euler
// rig directly.
class MLComputeUnit : public ComputeUnit, public UnitTables<MLCompiledTables> {
public:
    explicit MLComputeUnit(MemoryResource* memRes_);
    ~MLComputeUnit() override;

    ComputeUnitMetadata metadata() const override;

    MemoryResource* memRes;      // the unit's, for its block and its compile's scratch
    n2io::UnitId unit;           // the DNA3 operation unit compiled, its chunk the set of its LODs     [1]
    std::uint32_t numLODs;       //                                                                      [2]
    MLKernels kernels;           // the (instruction set, arm) table over the rig's sequence   [kernelsAVXPrecise(Float, xyz)]
    LaneWidths laneWidths;       // the rig's, what its instances stride by                      [{8, 8}]
    LaneTiling laneTiling;       // the table's tile, all zero without one                       [{8, 8, 5, 5}]
    RotationType rotationType;   //                                                              [EulerAngles]
    bool keeps;                  // `produced` holds a capture a finer compile reads                    [true]
    EulerConvention convention;  // the rig's, what the Transform rotations are expressed in     [xyz, + + +, degrees]
    std::uint32_t bufferSize;    // rows of the work buffer, the widest item's                  [48]
    // Per transform scatter: 1 where ml::jointMajor holds, set by the view.                         [1 0]
    Vector<std::uint8_t> jointMajors;
};

// The floats of a dispatch's work buffer at `stride`, `unit.bufferSize` rows of it, ahead of the mask weights in
// the dispatch's pool buffer. The block the plan sized for the unit holds them: the product fits.
inline std::size_t mlBufferLength(const MLComputeUnit& unit, Lane stride) {
    return paddedToCacheLines<float>(static_cast<std::size_t>(unit.bufferSize) * stride);
}

// `unit`'s block laid with `tables` and, where it keeps them, the operations `produced`, null where it keeps none, its
// values zeroed for layValues; called while `unit` holds no block. A table longer than a Lengths field holds, or a block the
// unit's block refuses, is refused (ModuleRefused), nothing allocated.
Result layTables(const MLTableVectors& tables, const MLOperationUnit* produced, MLComputeUnit* unit);

// `layers` packed into `net` in the kernels' block layout and value type, its layers and parameters appended to
// `tables`' and its values' lines to `tables->valuesLength`. A layer of a function no kernel runs (`ml::writesRows`) is
// packed Linear over zero weights and biases: it writes its rows, zeros over finite inputs and NaN over an input
// holding Inf or NaN, this evaluate's own value, so the layer behind it reads no row nothing wrote.
void packNetwork(ConstArrayView<MLSource::Layer> layers, const MLKernels* kernels, MLTableVectors* tables, MLNetwork* net);

// The values of `layers`, which packNetwork packed into `net`, written into `tables->values` where `net` places them,
// through `tables->layers`. Precondition: `tables->values` holds the lines packNetwork counted for `net`, zeroed: a
// padding value and the values of a layer no kernel runs stay zero.
void layValues(ConstArrayView<MLSource::Layer> layers, const MLKernels* kernels, const MLNetwork& net, MLCompiledTables* tables);

}  // namespace rl5
