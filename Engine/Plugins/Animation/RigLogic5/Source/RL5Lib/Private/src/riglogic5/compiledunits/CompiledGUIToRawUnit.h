// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/types/AddressSpace.h"

#include <dna3/Schema.h>

#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace format {

// One GUIToRaw compute unit's tables as its compile left them, one array a table of rl5::GUIToRawCompiledTables in the
// order of its block; then a chunk's first LOD and its LOD count, one entry a chunk, and what finer compiles read of the
// unit. A chunk's outputs are the entries of its outputSlots row that name a slot.
struct CompiledGUIToRawUnit
    : n2io::UnitDef<units::compiledGUIToRaw, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned, n2io::Derived> {
    static constexpr const char* unitLabel() {
        return "compiledGUIToRaw";
    }

    n2io::Array<CompiledSlotTable> slotTables;
    n2io::Array<CompiledSlotObject> slotObjects;
    n2io::Array<float> fromValues;
    n2io::Array<float> toValues;
    n2io::Array<float> slopeValues;
    n2io::Array<float> cutValues;
    n2io::Array<std::uint16_t> intervalsRemaining;
    n2io::Array<std::uint16_t> inputIndices;
    n2io::Array<std::uint16_t> outputIndices;
    n2io::Array<Slot> inputSlots;
    n2io::Array<Slot> outputSlots;
    n2io::Array<std::uint32_t> chunkLODFirsts;
    n2io::Array<std::uint32_t> chunkLODLengths;
    std::uint32_t entries;  // GUIToRawComputeUnit::entries
    std::uint32_t tailPadding;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::GUIToRawMappingUnit, n2io::Same>,
                                           n2io::Dependency<dna3::format::RawControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<dna3::format::GUIIdTableUnit, n2io::Singular>,
                                           n2io::Dependency<CompiledMetadataUnit, n2io::Singular>>;
};

static_assert(sizeof(CompiledGUIToRawUnit) == 216u && alignof(CompiledGUIToRawUnit) == 8u,
              "the compiled GUIToRaw unit is laid as it is");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::format::CompiledGUIToRawUnit> {
    using Unit = rl5::format::CompiledGUIToRawUnit;

    struct SlotTables : Field<Unit, decltype(Unit::slotTables), &Unit::slotTables> {
        static const std::size_t kOffset = offsetof(Unit, slotTables);
        static constexpr const char* name() {
            return "slotTables";
        }
    };
    struct SlotObjects : Field<Unit, decltype(Unit::slotObjects), &Unit::slotObjects> {
        static const std::size_t kOffset = offsetof(Unit, slotObjects);
        static constexpr const char* name() {
            return "slotObjects";
        }
    };
    struct FromValues : Field<Unit, decltype(Unit::fromValues), &Unit::fromValues> {
        static const std::size_t kOffset = offsetof(Unit, fromValues);
        static constexpr const char* name() {
            return "fromValues";
        }
    };
    struct ToValues : Field<Unit, decltype(Unit::toValues), &Unit::toValues> {
        static const std::size_t kOffset = offsetof(Unit, toValues);
        static constexpr const char* name() {
            return "toValues";
        }
    };
    struct SlopeValues : Field<Unit, decltype(Unit::slopeValues), &Unit::slopeValues> {
        static const std::size_t kOffset = offsetof(Unit, slopeValues);
        static constexpr const char* name() {
            return "slopeValues";
        }
    };
    struct CutValues : Field<Unit, decltype(Unit::cutValues), &Unit::cutValues> {
        static const std::size_t kOffset = offsetof(Unit, cutValues);
        static constexpr const char* name() {
            return "cutValues";
        }
    };
    struct IntervalsRemaining : Field<Unit, decltype(Unit::intervalsRemaining), &Unit::intervalsRemaining> {
        static const std::size_t kOffset = offsetof(Unit, intervalsRemaining);
        static constexpr const char* name() {
            return "intervalsRemaining";
        }
    };
    struct InputIndices : Field<Unit, decltype(Unit::inputIndices), &Unit::inputIndices> {
        static const std::size_t kOffset = offsetof(Unit, inputIndices);
        static constexpr const char* name() {
            return "inputIndices";
        }
    };
    struct OutputIndices : Field<Unit, decltype(Unit::outputIndices), &Unit::outputIndices> {
        static const std::size_t kOffset = offsetof(Unit, outputIndices);
        static constexpr const char* name() {
            return "outputIndices";
        }
    };
    struct InputSlots : Field<Unit, decltype(Unit::inputSlots), &Unit::inputSlots>,
                        rl5::format::SlotsOf<rl5::AddressSpace::Control> {
        static const std::size_t kOffset = offsetof(Unit, inputSlots);
        static constexpr const char* name() {
            return "inputSlots";
        }
    };
    struct OutputSlots : Field<Unit, decltype(Unit::outputSlots), &Unit::outputSlots>,
                         rl5::format::SlotsOf<rl5::AddressSpace::Control> {
        static const std::size_t kOffset = offsetof(Unit, outputSlots);
        static constexpr const char* name() {
            return "outputSlots";
        }
    };
    struct ChunkLODFirsts : Field<Unit, decltype(Unit::chunkLODFirsts), &Unit::chunkLODFirsts> {
        static const std::size_t kOffset = offsetof(Unit, chunkLODFirsts);
        static constexpr const char* name() {
            return "chunkLODFirsts";
        }
    };
    struct ChunkLODLengths : Field<Unit, decltype(Unit::chunkLODLengths), &Unit::chunkLODLengths> {
        static const std::size_t kOffset = offsetof(Unit, chunkLODLengths);
        static constexpr const char* name() {
            return "chunkLODLengths";
        }
    };
    struct Entries : Field<Unit, decltype(Unit::entries), &Unit::entries> {
        static const std::size_t kOffset = offsetof(Unit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    struct TailPadding : Field<Unit, decltype(Unit::tailPadding), &Unit::tailPadding> {
        static const std::size_t kOffset = offsetof(Unit, tailPadding);
        static constexpr const char* name() {
            return "tailPadding";
        }
    };
    using Fields = reflect::FieldList<SlotTables,
                                      SlotObjects,
                                      FromValues,
                                      ToValues,
                                      SlopeValues,
                                      CutValues,
                                      IntervalsRemaining,
                                      InputIndices,
                                      OutputIndices,
                                      InputSlots,
                                      OutputSlots,
                                      ChunkLODFirsts,
                                      ChunkLODLengths,
                                      Entries,
                                      TailPadding>;
};

}  // namespace n2io
