// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <dna3/DNA.h>
#include <dna3/Types.h>
#include <n2io/Buffer.h>
#include <n2io/TypeDefs.h>
#include <tdm/TDM.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

class ComputeUnit;

constexpr std::uint32_t kUnresolved = static_cast<std::uint32_t>(-1);

// An operation of an mlOperationIdTable unit as a finer unit's compile reads it: `width` the rows a consumer reads
// (MLSource::widthOf), a Gather's number of inputs; `numRegions` a Gather's number of regions. Both 32 bits: a Gather's
// inputs may repeat a control, and its regions are not held distinct, so neither is bounded by a space's slots.
struct MLOperationLists {
    PersistentId id;
    std::uint32_t width;
    std::uint32_t numRegions;
    dna3::MLOperationType type;
    std::uint8_t reserved[7];
};

static_assert(sizeof(MLOperationLists) == 32ul, "an MLOperationLists is laid in a unit's block as it is");

// Of one mlOperationIdTable unit, the operations a finer compile reads, `operations` in ordinal order: every Network and
// WeightedSum producing rows and the Gathers producing rows that a compile from source or a dump keeps. An operation
// producing none is no dependency a finer unit can take, so a lookup not finding it answers as one finding it does.
// `lists` holds the Gathers' lists in the order of `operations`, as authored (a null input null).
struct MLOperationUnit {
    struct Lengths {
        std::uint32_t operations;
        std::uint32_t ids;
    };
    struct Lists {
        ConstArrayView<PersistentId> inputs;
        ConstArrayView<PersistentId> regions;
    };

    ArrayView<MLOperationLists> operations;
    ArrayView<PersistentId> lists;

    static MLOperationUnit layOut(const Lengths& lengths, BlockLayout* layout);

    // Null where the unit holds no such operation.
    const MLOperationLists* find(PersistentId operation) const;
    // The ids of `lists` an entry of `type` holds, in 64 bits: a Gather's `width` inputs and `numRegions` regions, any other
    // none.
    static std::uint64_t numIdsOf(dna3::MLOperationType type, std::uint64_t width, std::uint64_t numRegions) {
        return (type == dna3::MLOperationType::Gather) ? (width + numRegions) : 0u;
    }
    // The lists of `operation`, an entry of `operations`: empty but for a Gather's.
    Lists listsOf(const MLOperationLists& operation) const;
    // The lists of `operation` whose ids start at `offset` of `lists`: its inputs, then its regions.
    Lists listsAt(const MLOperationLists& operation, std::uint64_t offset) const {
        if (numIdsOf(operation.type, operation.width, operation.numRegions) == 0u) {
            return Lists{};
        }
        return Lists{ConstArrayView<PersistentId>{lists.data() + offset, operation.width},
                     ConstArrayView<PersistentId>{lists.data() + offset + operation.width, operation.numRegions}};
    }
    std::size_t bytes() const;
    // Of these entries, `marks[i]` 1 for each the ML unit at `unitId` of `fragment` keeps, else 0: each Network and
    // WeightedSum, and each Gather a dependency of an operation of a finer chunk names (a chunk whose stated set holds
    // every LOD of `unitId`'s). Precondition: `fragment` holds every unit it lists; a table it does not list names none.
    Vector<std::uint8_t> finerNamedGathers(const Fragment& fragment, n2io::UnitId unitId, MemoryResource* memRes) const;

private:
    // Into `marks`, parallel to `operations`, 1 for each Gather a dependency of an operation of the operation table unit
    // `id` of `fragment` names.
    void markNamedBy(const Fragment& fragment, n2io::UnitId id, Vector<std::uint8_t>* marks) const;
};

// The ML operations of one DNA3 operation unit in table order (the order DNA3 breaks the derived
// evaluation order's ties by), each with its configuration record, the
// row of its kind's unit naming it: `targets[i]` indexes the list of the operation's kind, kUnresolved
// when no row of the unit names it (a row lives at its operation's unit; one stored elsewhere is dna3algo's
// MLOperationConfigurationOwnerInvalid and configures nothing). A dependency on an operation of a coarser unit
// is appended after the unit's own, the first `own`: a Network or WeightedSum as an import, typed Gather,
// whose target indexes `imports` and whose rows are the producer's outputs where they live, its
// Intermediate slots; a Gather as itself with the coarser row's inputs and regions, gathered again by
// this unit, since a Gather holds no Intermediate slot. A coarser unit's operations are what the ML unit `published`
// holds at its id, else read from its Ready unit. Records view the fragment's columns and the published units' kept lists
// in place, so a Source lives inside the compile call that reads it.
struct MLSource {
    struct Operation {
        PersistentId id;
        dna3::MLOperationType type;
        ConstArrayView<PersistentId> regions;
        ConstArrayView<PersistentId> dependencies;  // in list order; a null entry is a removed dependency's place, kept so a
                                                    // WeightedSum's weight k stays dependency k's, and names nothing
        bool imported;
    };
    // One layer as DNA3 authors it: `weights` row-major, one input-weight vector per output.
    struct Layer {
        std::uint32_t inputs;
        std::uint32_t outputs;
        dna3::MLActivationFunctionType activation;
        ConstArrayView<float> params;
        ConstArrayView<float> weights;
        ConstArrayView<float> biases;
    };
    // `layers`/`numLayers` span `MLSource::layers`.
    struct Network {
        std::uint32_t layers;
        std::uint32_t numLayers;
    };
    struct Gather {
        ConstArrayView<PersistentId> inputs;
    };
    // `numOutputs` is the first named dependency's width, zero when it names none.
    struct WeightedSum {
        ConstArrayView<float> weights;
        std::uint32_t numOutputs;
    };
    struct ControlScatter {
        ConstArrayView<PersistentId> outputs;
        ConstArrayView<float> defaults;
        ConstArrayView<std::uint32_t> sources;
    };
    struct TransformScatter {
        ConstArrayView<PersistentId> joints;
        ConstArrayView<JointAttribute> attributes;
        ConstArrayView<std::uint32_t> sources;
        tdm::coord_sys coordinateSystem;
        tdm::rot_seq rotationSequence;
        tdm::rot_sign rotationSigns;
        dna3::TranslationMeasure translationMeasure;
        dna3::RotationMeasure rotationMeasure;
    };
    // A coarser unit's operation this unit reads: `width` the rows a consumer reads, its record's output
    // count; `span` the slots its Intermediate object holds, `ml::intermediateWidth` of them.
    struct Import {
        PersistentId operation;
        std::uint32_t width;
        std::uint32_t span;
    };

    Vector<Operation> operations;
    std::size_t own;
    Vector<std::uint32_t> targets;
    n2io::UnitId unit;
    n2io::Buffer<const PersistentId>
        ids;  // the unit's id column; `indices[slot]` its operation's index, kUnresolved for a null id
    Vector<std::uint32_t> indices;
    Vector<Import> imports;
    Vector<Network> networks;
    Vector<Layer> layers;
    Vector<Gather> gathers;
    Vector<WeightedSum> weightedSums;
    Vector<ControlScatter> controlScatters;
    Vector<TransformScatter> transformScatters;
    // The rig's conventions, what the Transform space's translations and rotations are expressed in.
    tdm::coord_sys coordinateSystem;
    tdm::rot_seq rotationSequence;
    tdm::rot_sign rotationSigns;
    dna3::TranslationMeasure translationMeasure;
    dna3::RotationMeasure rotationMeasure;

    explicit MLSource(MemoryResource* memRes);
    ~MLSource();

    MLSource(const MLSource&) = delete;
    MLSource& operator=(const MLSource&) = delete;

    // The operations of the operation table's unit `unit` with their records read from the unit, and the imports
    // they depend on; NotResident where a table the unit reads at `unit` is listed but not loaded, or where no
    // coarser id holds a dependency the unit does not hold and one it was looked for at is neither kept nor loaded, a coarser
    // unit's operations being what the ML unit `published` holds at its id, else read from its unit;
    // ModuleRefused where a dependency names an operation no unit at `unit` or coarser holds or one that produces no
    // rows, where the unit holds more operations than types, or where no coarser id holds a dependency, none it was looked
    // for at waits and the read of one refused (a coarser unit's read refuses as this one would). A refusal of one
    // dependency stands over another's NotResident. A coarser id is another chunk whose stated set holds every LOD of
    // `unit`'s; at a chunk stating no LOD nothing is read. `captured`, where not null, the unit lists an operation table at
    // `unit` and a finer id lists one (ml::finerListsOperations), captures the unit's operations as a finer compile reads
    // them, every Gather among them: ModuleRefused, nothing captured, where its Gathers' inputs and regions together pass
    // what a 32-bit length holds. No table of a finer unit is read.
    Result read(const Fragment& fragment,
                const ResidentUnits& resident,
                ConstArrayView<const ComputeUnit*> published,
                Captured<MLOperationUnit>* captured,
                n2io::UnitId unit,
                MemoryResource* memRes);

    // Position in `operations` of the unit's or the coarser units' operation with the id; kUnresolved when
    // there is none.
    std::uint32_t indexOf(PersistentId operation) const;

    // The rows a consumer reads of the operation: a Gather's inputs, an import's width, a Network's
    // last layer's outputs, a WeightedSum's output count; zero for a scatter or an unresolved target.
    std::uint32_t widthOf(std::size_t index) const;

    // The rows the record of `type` at `target` (an index into the list of that kind) produces.
    std::uint32_t recordWidth(dna3::MLOperationType type, std::uint32_t target) const;

    // The factors take a translation row and an Euler row of `record` into the rig's measure; an Euler rig spells
    // its angles in degrees under every rotation measure but Radian.
    float translationFactor(const TransformScatter& record) const;
    float eulerFactor(const TransformScatter& record) const;
    bool inDegrees(const TransformScatter& record) const;
    bool inDegrees() const;

    ConstArrayView<Layer> layersOf(std::uint32_t network) const {
        const Network& record = networks[network];
        return ConstArrayView<Layer>{layers.data() + record.layers, record.numLayers};
    }
};

namespace ml {

// The rows an operation of `type` producing `width` rows takes in Intermediate: a network's last layer
// padded to the half block of four rows its kernel writes.
std::uint32_t intermediateWidth(dna3::MLOperationType type, std::uint32_t width);

// Whether a chunk whose stated set `unitId`'s holds every LOD of lists an operation table: the one rule of what a finer
// compile reads of the unit's operations.
bool finerListsOperations(const ResidentUnits& loaded, n2io::UnitId unitId);

// The width each operation of the id table unit `lod` takes in Intermediate, parallel to the unit's ids: where
// finerListsOperations, every Network and WeightedSum `intermediateWidth` of its number of outputs from the rows of the
// unit (a network's last layer's outputs, a weighted sum's number of outputs, through its chain of first dependencies into
// the coarser units as MLSource::read takes them), whether or not a finer unit reads it: which does is a fact of the
// finer units, and a unit's reserve reads none. A Gather, a scatter, an operation without a row and every operation of
// any other unit take none, and an operation of width zero holds no slot: `RigLogic::bind` answers UnknownObject for it,
// over source and compiled units alike. Where a table of rows at `lod` is listed and not loaded, the widths are those
// kept by the unit `published` holds at `lod`, which its compile counted from those rows: a compiled form restored there
// sizes and assigns the table with no source unit loaded. False, with `widths` as they were, where such a table waits
// and no unit published there keeps them, where the operation table is listed and not loaded, or where a coarser id the chain
// is followed into is neither held by the ML unit `published` holds there nor loaded: a row not read would leave its
// operation no width for good. A chain that passes a coarser id whose read refuses, and none that waits, takes none,
// and the call is then true whatever another chain waits for: MLSource::read refuses the unit for good.
bool operationWidths(const Fragment& fragment,
                     const ResidentUnits& loaded,
                     ConstArrayView<const ComputeUnit*> published,
                     std::uint32_t lod,
                     Vector<std::uint32_t>* widths);

// A source index that names every row.
constexpr std::uint32_t kEveryRow = 0xFFFFFFFFu;

}  // namespace ml

}  // namespace rl5
