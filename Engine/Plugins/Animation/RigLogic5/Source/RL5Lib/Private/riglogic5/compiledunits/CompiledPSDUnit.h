// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/modules/psd/PSDComputeUnit.h"
#include "riglogic5/types/AddressSpace.h"

#include <dna3/Schema.h>

#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace format {

// One PSD compute unit's tables as its compile left them, one array a table of rl5::PSDCompiledTables in the order of
// its block, and `lodEnds`, one past each chunk's run of LODs as its compile configured it (a run starts at the one
// before's end); nothing the machine chose (the lane tiling is formed again).
struct CompiledPSDUnit : n2io::UnitDef<units::compiledPSD, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned, n2io::Derived> {
    static constexpr const char* unitLabel() {
        return "compiledPSD";
    }

    n2io::Array<CompiledSlotTable> slotTables;
    n2io::Array<CompiledSlotObject> slotObjects;
    n2io::Array<PSDNet> nets;
    n2io::Array<PSDChunk> chunks;
    n2io::Array<Slot> inputSlots;
    n2io::Array<Slot> outputSlots;
    n2io::Array<std::uint16_t> inputIndices;
    n2io::Array<std::uint32_t> lodEnds;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::PSDControlIdTableUnit, n2io::Same>,
                                           n2io::Dependency<CompiledMetadataUnit, n2io::Singular>>;
};

static_assert(sizeof(CompiledPSDUnit) == 128u && alignof(CompiledPSDUnit) == 8u, "the compiled PSD unit is laid as it is");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::PSDNet> {
    struct Offset : Field<rl5::PSDNet, decltype(rl5::PSDNet::offset), &rl5::PSDNet::offset> {
        static const std::size_t kOffset = offsetof(rl5::PSDNet, offset);
        static constexpr const char* name() {
            return "offset";
        }
    };
    struct Size : Field<rl5::PSDNet, decltype(rl5::PSDNet::size), &rl5::PSDNet::size> {
        static const std::size_t kOffset = offsetof(rl5::PSDNet, size);
        static constexpr const char* name() {
            return "size";
        }
    };
    struct Weight : Field<rl5::PSDNet, decltype(rl5::PSDNet::weight), &rl5::PSDNet::weight> {
        static const std::size_t kOffset = offsetof(rl5::PSDNet, weight);
        static constexpr const char* name() {
            return "weight";
        }
    };
    using Fields = reflect::FieldList<Offset, Size, Weight>;
};

template<>
struct Reflect<rl5::PSDChunk> {
    struct NetsOffset : Field<rl5::PSDChunk, decltype(rl5::PSDChunk::netsOffset), &rl5::PSDChunk::netsOffset> {
        static const std::size_t kOffset = offsetof(rl5::PSDChunk, netsOffset);
        static constexpr const char* name() {
            return "netsOffset";
        }
    };
    struct NumNets : Field<rl5::PSDChunk, decltype(rl5::PSDChunk::numNets), &rl5::PSDChunk::numNets> {
        static const std::size_t kOffset = offsetof(rl5::PSDChunk, numNets);
        static constexpr const char* name() {
            return "numNets";
        }
    };
    struct NumInputs : Field<rl5::PSDChunk, decltype(rl5::PSDChunk::numInputs), &rl5::PSDChunk::numInputs> {
        static const std::size_t kOffset = offsetof(rl5::PSDChunk, numInputs);
        static constexpr const char* name() {
            return "numInputs";
        }
    };
    using Fields = reflect::FieldList<NetsOffset, NumNets, NumInputs>;
};

template<>
struct Reflect<rl5::format::CompiledPSDUnit> {
    struct SlotTables : Field<rl5::format::CompiledPSDUnit,
                              decltype(rl5::format::CompiledPSDUnit::slotTables),
                              &rl5::format::CompiledPSDUnit::slotTables> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledPSDUnit, slotTables);
        static constexpr const char* name() {
            return "slotTables";
        }
    };
    struct SlotObjects : Field<rl5::format::CompiledPSDUnit,
                               decltype(rl5::format::CompiledPSDUnit::slotObjects),
                               &rl5::format::CompiledPSDUnit::slotObjects> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledPSDUnit, slotObjects);
        static constexpr const char* name() {
            return "slotObjects";
        }
    };
    struct Nets
        : Field<rl5::format::CompiledPSDUnit, decltype(rl5::format::CompiledPSDUnit::nets), &rl5::format::CompiledPSDUnit::nets> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledPSDUnit, nets);
        static constexpr const char* name() {
            return "nets";
        }
    };
    struct InputIndices : Field<rl5::format::CompiledPSDUnit,
                                decltype(rl5::format::CompiledPSDUnit::inputIndices),
                                &rl5::format::CompiledPSDUnit::inputIndices> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledPSDUnit, inputIndices);
        static constexpr const char* name() {
            return "inputIndices";
        }
    };
    struct InputSlots : Field<rl5::format::CompiledPSDUnit,
                              decltype(rl5::format::CompiledPSDUnit::inputSlots),
                              &rl5::format::CompiledPSDUnit::inputSlots>,
                        rl5::format::SlotsOf<rl5::AddressSpace::Control> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledPSDUnit, inputSlots);
        static constexpr const char* name() {
            return "inputSlots";
        }
    };
    struct OutputSlots : Field<rl5::format::CompiledPSDUnit,
                               decltype(rl5::format::CompiledPSDUnit::outputSlots),
                               &rl5::format::CompiledPSDUnit::outputSlots>,
                         rl5::format::SlotsOf<rl5::AddressSpace::Control> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledPSDUnit, outputSlots);
        static constexpr const char* name() {
            return "outputSlots";
        }
    };
    struct Chunks : Field<rl5::format::CompiledPSDUnit,
                          decltype(rl5::format::CompiledPSDUnit::chunks),
                          &rl5::format::CompiledPSDUnit::chunks> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledPSDUnit, chunks);
        static constexpr const char* name() {
            return "chunks";
        }
    };
    struct LODEnds : Field<rl5::format::CompiledPSDUnit,
                           decltype(rl5::format::CompiledPSDUnit::lodEnds),
                           &rl5::format::CompiledPSDUnit::lodEnds> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledPSDUnit, lodEnds);
        static constexpr const char* name() {
            return "lodEnds";
        }
    };
    using Fields = reflect::FieldList<SlotTables, SlotObjects, Nets, Chunks, InputSlots, OutputSlots, InputIndices, LODEnds>;
};

}  // namespace n2io
