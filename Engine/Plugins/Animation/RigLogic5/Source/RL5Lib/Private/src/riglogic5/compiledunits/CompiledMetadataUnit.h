// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/types/AddressSpace.h"

#include <n2io/PersistentId.h>
#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/TypeDefs.h>
#include <n2io/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace units {

// No id of DNA3's schema starts with "rl".
constexpr n2io::UnitType compiledMetadata = n2io::sid4("rlcm");
constexpr n2io::UnitType compiledPSD = n2io::sid4("rlps");
constexpr n2io::UnitType compiledAnimatedMaps = n2io::sid4("rlam");
constexpr n2io::UnitType compiledBlendShapeChannels = n2io::sid4("rlbs");
constexpr n2io::UnitType compiledGUIToRaw = n2io::sid4("rlgr");
constexpr n2io::UnitType compiledJoints = n2io::sid4("rljt");
constexpr n2io::UnitType compiledTwist = n2io::sid4("rltw");
constexpr n2io::UnitType compiledSwing = n2io::sid4("rlsw");
constexpr n2io::UnitType compiledConstraints = n2io::sid4("rlcn");
constexpr n2io::UnitType compiledML = n2io::sid4("rlml");
constexpr n2io::UnitType compiledRBF = n2io::sid4("rlrb");
constexpr n2io::UnitType compiledJointsSingleton = n2io::sid4("rljs");
constexpr n2io::UnitType compiledGUIToRawSingleton = n2io::sid4("rlgs");

}  // namespace units

namespace format {

// One module that dumped. `blockLayout`: the module's `ModuleMetadata::blockLayout` at the dump. `instructionSet` and
// `floatingPointModel`: the kernel variant the dumping rig ran; a restore never reads them, and the Content check reads
// the instruction set alone, the one of the two a compile reads.
struct CompiledModule {
    n2io::UnitType compiledUnitType;
    std::uint32_t compiledFormat;
    std::uint16_t blockLayout;
    InstructionSet instructionSet;
    FloatingPointModel floatingPointModel;
};

static_assert(sizeof(CompiledModule) == 12u && alignof(CompiledModule) == 4u && offsetof(CompiledModule, blockLayout) == 8u &&
                  offsetof(CompiledModule, instructionSet) == 10u && offsetof(CompiledModule, floatingPointModel) == 11u,
              "a CompiledModule is laid as it is");

// An id at which a listed module's compile made no unit as a property of the fragment alone, and the dump wrote none:
// the fragment lists no unit type of the module there, or the module, asked at an id the dumping rig evaluated,
// declared no chunk and kept nothing. A restore publishes the id with no unit and asks no module. An id of a listed module
// holding neither a compiled unit nor an entry here - one the dumping rig had not compiled, evaluated at no LOD of it, or whose
// unit is evicted since - compiles from source.
struct CompiledUnitlessId {
    n2io::UnitType compiledUnitType;
    n2io::UnitId id;
};

static_assert(sizeof(CompiledUnitlessId) == 8u && alignof(CompiledUnitlessId) == 4u, "a CompiledUnitlessId is laid as it is");

// One source unit of the fragment, its manifest hash at the dump.
struct CompiledSource {
    n2io::UnitType type;
    n2io::VersionType version;
    n2io::UnitId id;
    std::uint32_t padding;
    std::uint64_t hash;
};

static_assert(sizeof(CompiledSource) == 24u && alignof(CompiledSource) == 8u, "a CompiledSource is laid as it is");

// One id table of the unit's fragment its slots lie in: the table of `objectType` in `space` at `unitId`, `length`
// slots.
struct CompiledSlotTable {
    n2io::UnitId unitId;
    n2io::ObjectType objectType;
    AddressSpace space;
    std::uint8_t padding;
    Slot length;
    std::uint16_t tailPadding;
};

static_assert(sizeof(CompiledSlotTable) == 12u && alignof(CompiledSlotTable) == 4u, "a CompiledSlotTable is laid as it is");

// One object of another fragment the unit's slots lie in: its `length` slots of `space`, a joint's in Transform the
// configuration's stride.
struct CompiledSlotObject {
    n2io::PersistentId object;
    AddressSpace space;
    std::uint8_t padding;
    Slot length;
    std::uint32_t tailPadding;
};

static_assert(sizeof(CompiledSlotObject) == 24u && alignof(CompiledSlotObject) == 8u, "a CompiledSlotObject is laid as it is");

// The tag of a Reflect field holding slots of `TSpace`: an Array<Slot> of a unit, or a Slot of a record of one. A
// compiled unit's slots are numbers in its own layout: in each space they run from 0 over its `slotTables` of that
// space in list order, then its `slotObjects` of that space, each taking `length` numbers; kInvalidSlot names none.
template<AddressSpace TSpace>
struct SlotsOf {
    static constexpr AddressSpace kSlotSpace = TSpace;
};

// The tag of a unit's array field holding one block array's bytes as `TValueType`'s values: consecutive fields so
// tagged are that one array, held by the field of the compile's storage type, every other empty.
template<FloatingPointType TValueType>
struct ValuesOf {
    static constexpr FloatingPointType kValueType = TValueType;
};

// What a build must have to restore a fragment's compiled units, each flag of the units it touches (combinable bits); a
// new flag is a bit.
enum class CompiledMetadataFlags : std::uint32_t {
    None = 0,
    // Every typed span of the fragment's compiled units (consecutive `ValuesOf` fields) is held by its HalfFloat field;
    // clear: by its Float field. The one record of the storage type the units were made in; it touches the units that
    // hold a typed span alone.
    HalfFloats = 1 << 0,
};

constexpr CompiledMetadataFlags operator|(CompiledMetadataFlags a, CompiledMetadataFlags b) {
    return static_cast<CompiledMetadataFlags>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

constexpr bool anyOf(CompiledMetadataFlags flags, CompiledMetadataFlags query) {
    return (static_cast<std::uint32_t>(flags) & static_cast<std::uint32_t>(query)) != 0u;
}

// What a fragment's compiled units were made under, the pruning thresholds aside: what the Metadata check holds against the
// build, the Configuration and the fragment's source units. Derived: made from the fragment's other units, evicted at any time.
// A compiled block depends on the facts this unit records and the Metadata check holds against the reading rig (the
// storage type `flags` states among them: another one than the reading rig's active one refuses the units that
// hold a typed span, which compile from source); a value a kernel variant computes may also depend on the variant each
// `CompiledModule` records.
struct CompiledMetadataUnit
    : n2io::UnitDef<units::compiledMetadata, n2io::rev(2, 0), n2io::rev(3, 0), n2io::Singleton, n2io::Derived> {
    static constexpr const char* unitLabel() {
        return "compiledMetadata";
    }

    // The compiled metadata's own flags (what this fragment's compiled units were compiled as), not N2IO's unit flags.
    CompiledMetadataFlags flags;
    float translationPruningThreshold;
    float rotationPruningThreshold;
    float scalePruningThreshold;
    RotationType rotationType;
    std::uint8_t padding[7];
    // A plain scalar, no reference cell: an edit that stales it changes a source unit's hash.
    n2io::PersistentId guiMapping;
    n2io::Array<CompiledModule> modules;
    // Every unit of the fragment of a type of `impl::CompiledSources::types`, in key order (type, version, id).
    n2io::Array<CompiledSource> sources;
    // In key order (compiledUnitType, id).
    n2io::Array<CompiledUnitlessId> unitlessIds;
    // Every id table of the fragment the dumping rig reserved whose slot widths are read from units beside it (ML's
    // operations), in key order (space, unitId, objectType): the length a reserve lays such a table at ahead of every
    // compiled unit, where the fragment's compiled form stands and its id table is Ready, reading none of those units; a
    // unit's own `slotTables` entry numbers that unit's slots and is refused where it is not the length the table is
    // reserved at.
    n2io::Array<CompiledSlotTable> slotTables;

    using DependsOn = n2io::DependencyList<>;
};

static_assert(sizeof(CompiledMetadataUnit) == 104u && alignof(CompiledMetadataUnit) == 8u,
              "the compiled-metadata unit is laid as it is");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::format::CompiledModule> {
    struct CompiledUnitType : Field<rl5::format::CompiledModule,
                                    decltype(rl5::format::CompiledModule::compiledUnitType),
                                    &rl5::format::CompiledModule::compiledUnitType> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledModule, compiledUnitType);
        static constexpr const char* name() {
            return "compiledUnitType";
        }
    };
    struct CompiledFormat : Field<rl5::format::CompiledModule,
                                  decltype(rl5::format::CompiledModule::compiledFormat),
                                  &rl5::format::CompiledModule::compiledFormat> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledModule, compiledFormat);
        static constexpr const char* name() {
            return "compiledFormat";
        }
    };
    struct BlockLayout : Field<rl5::format::CompiledModule,
                               decltype(rl5::format::CompiledModule::blockLayout),
                               &rl5::format::CompiledModule::blockLayout> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledModule, blockLayout);
        static constexpr const char* name() {
            return "blockLayout";
        }
    };
    struct InstructionSet : Field<rl5::format::CompiledModule,
                                  decltype(rl5::format::CompiledModule::instructionSet),
                                  &rl5::format::CompiledModule::instructionSet> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledModule, instructionSet);
        static constexpr const char* name() {
            return "instructionSet";
        }
    };
    struct FloatingPointModel : Field<rl5::format::CompiledModule,
                                      decltype(rl5::format::CompiledModule::floatingPointModel),
                                      &rl5::format::CompiledModule::floatingPointModel> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledModule, floatingPointModel);
        static constexpr const char* name() {
            return "floatingPointModel";
        }
    };
    using Fields = reflect::FieldList<CompiledUnitType, CompiledFormat, BlockLayout, InstructionSet, FloatingPointModel>;
};

template<>
struct Reflect<rl5::format::CompiledUnitlessId> {
    using Record = rl5::format::CompiledUnitlessId;
    struct CompiledUnitType : Field<Record, decltype(Record::compiledUnitType), &Record::compiledUnitType> {
        static const std::size_t kOffset = offsetof(Record, compiledUnitType);
        static constexpr const char* name() {
            return "compiledUnitType";
        }
    };
    struct Id : Field<Record, decltype(Record::id), &Record::id> {
        static const std::size_t kOffset = offsetof(Record, id);
        static constexpr const char* name() {
            return "id";
        }
    };
    using Fields = reflect::FieldList<CompiledUnitType, Id>;
};

template<>
struct Reflect<rl5::format::CompiledSource> {
    struct Type
        : Field<rl5::format::CompiledSource, decltype(rl5::format::CompiledSource::type), &rl5::format::CompiledSource::type> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledSource, type);
        static constexpr const char* name() {
            return "type";
        }
    };
    struct Version : Field<rl5::format::CompiledSource,
                           decltype(rl5::format::CompiledSource::version),
                           &rl5::format::CompiledSource::version> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledSource, version);
        static constexpr const char* name() {
            return "version";
        }
    };
    struct Id : Field<rl5::format::CompiledSource, decltype(rl5::format::CompiledSource::id), &rl5::format::CompiledSource::id> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledSource, id);
        static constexpr const char* name() {
            return "id";
        }
    };
    struct Padding : Field<rl5::format::CompiledSource,
                           decltype(rl5::format::CompiledSource::padding),
                           &rl5::format::CompiledSource::padding> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledSource, padding);
        static constexpr const char* name() {
            return "padding";
        }
    };
    struct Hash
        : Field<rl5::format::CompiledSource, decltype(rl5::format::CompiledSource::hash), &rl5::format::CompiledSource::hash> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledSource, hash);
        static constexpr const char* name() {
            return "hash";
        }
    };
    using Fields = reflect::FieldList<Type, Version, Id, Padding, Hash>;
};

template<>
struct Reflect<rl5::format::CompiledSlotTable> {
    using Record = rl5::format::CompiledSlotTable;
    struct UnitId : Field<Record, decltype(Record::unitId), &Record::unitId> {
        static const std::size_t kOffset = offsetof(Record, unitId);
        static constexpr const char* name() {
            return "unitId";
        }
    };
    struct ObjectType : Field<Record, decltype(Record::objectType), &Record::objectType> {
        static const std::size_t kOffset = offsetof(Record, objectType);
        static constexpr const char* name() {
            return "objectType";
        }
    };
    struct Space : Field<Record, decltype(Record::space), &Record::space> {
        static const std::size_t kOffset = offsetof(Record, space);
        static constexpr const char* name() {
            return "space";
        }
    };
    struct Padding : Field<Record, decltype(Record::padding), &Record::padding> {
        static const std::size_t kOffset = offsetof(Record, padding);
        static constexpr const char* name() {
            return "padding";
        }
    };
    struct Length : Field<Record, decltype(Record::length), &Record::length> {
        static const std::size_t kOffset = offsetof(Record, length);
        static constexpr const char* name() {
            return "length";
        }
    };
    struct TailPadding : Field<Record, decltype(Record::tailPadding), &Record::tailPadding> {
        static const std::size_t kOffset = offsetof(Record, tailPadding);
        static constexpr const char* name() {
            return "tailPadding";
        }
    };
    using Fields = reflect::FieldList<UnitId, ObjectType, Space, Padding, Length, TailPadding>;
};

template<>
struct Reflect<rl5::format::CompiledSlotObject> {
    using Record = rl5::format::CompiledSlotObject;
    struct Object : Field<Record, decltype(Record::object), &Record::object> {
        static const std::size_t kOffset = offsetof(Record, object);
        static constexpr const char* name() {
            return "object";
        }
    };
    struct Space : Field<Record, decltype(Record::space), &Record::space> {
        static const std::size_t kOffset = offsetof(Record, space);
        static constexpr const char* name() {
            return "space";
        }
    };
    struct Padding : Field<Record, decltype(Record::padding), &Record::padding> {
        static const std::size_t kOffset = offsetof(Record, padding);
        static constexpr const char* name() {
            return "padding";
        }
    };
    struct Length : Field<Record, decltype(Record::length), &Record::length> {
        static const std::size_t kOffset = offsetof(Record, length);
        static constexpr const char* name() {
            return "length";
        }
    };
    struct TailPadding : Field<Record, decltype(Record::tailPadding), &Record::tailPadding> {
        static const std::size_t kOffset = offsetof(Record, tailPadding);
        static constexpr const char* name() {
            return "tailPadding";
        }
    };
    using Fields = reflect::FieldList<Object, Space, Padding, Length, TailPadding>;
};

template<>
struct Reflect<rl5::format::CompiledMetadataUnit> {
    struct Flags : Field<rl5::format::CompiledMetadataUnit,
                         decltype(rl5::format::CompiledMetadataUnit::flags),
                         &rl5::format::CompiledMetadataUnit::flags> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledMetadataUnit, flags);
        static constexpr const char* name() {
            return "flags";
        }
    };
    struct RotationType : Field<rl5::format::CompiledMetadataUnit,
                                decltype(rl5::format::CompiledMetadataUnit::rotationType),
                                &rl5::format::CompiledMetadataUnit::rotationType> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledMetadataUnit, rotationType);
        static constexpr const char* name() {
            return "rotationType";
        }
    };
    struct Padding : Field<rl5::format::CompiledMetadataUnit,
                           decltype(rl5::format::CompiledMetadataUnit::padding),
                           &rl5::format::CompiledMetadataUnit::padding> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledMetadataUnit, padding);
        static constexpr const char* name() {
            return "padding";
        }
    };
    struct TranslationPruningThreshold : Field<rl5::format::CompiledMetadataUnit,
                                               decltype(rl5::format::CompiledMetadataUnit::translationPruningThreshold),
                                               &rl5::format::CompiledMetadataUnit::translationPruningThreshold> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledMetadataUnit, translationPruningThreshold);
        static constexpr const char* name() {
            return "translationPruningThreshold";
        }
    };
    struct RotationPruningThreshold : Field<rl5::format::CompiledMetadataUnit,
                                            decltype(rl5::format::CompiledMetadataUnit::rotationPruningThreshold),
                                            &rl5::format::CompiledMetadataUnit::rotationPruningThreshold> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledMetadataUnit, rotationPruningThreshold);
        static constexpr const char* name() {
            return "rotationPruningThreshold";
        }
    };
    struct ScalePruningThreshold : Field<rl5::format::CompiledMetadataUnit,
                                         decltype(rl5::format::CompiledMetadataUnit::scalePruningThreshold),
                                         &rl5::format::CompiledMetadataUnit::scalePruningThreshold> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledMetadataUnit, scalePruningThreshold);
        static constexpr const char* name() {
            return "scalePruningThreshold";
        }
    };
    struct GuiMapping : Field<rl5::format::CompiledMetadataUnit,
                              decltype(rl5::format::CompiledMetadataUnit::guiMapping),
                              &rl5::format::CompiledMetadataUnit::guiMapping> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledMetadataUnit, guiMapping);
        static constexpr const char* name() {
            return "guiMapping";
        }
    };
    struct Modules : Field<rl5::format::CompiledMetadataUnit,
                           decltype(rl5::format::CompiledMetadataUnit::modules),
                           &rl5::format::CompiledMetadataUnit::modules> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledMetadataUnit, modules);
        static constexpr const char* name() {
            return "modules";
        }
    };
    struct Sources : Field<rl5::format::CompiledMetadataUnit,
                           decltype(rl5::format::CompiledMetadataUnit::sources),
                           &rl5::format::CompiledMetadataUnit::sources> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledMetadataUnit, sources);
        static constexpr const char* name() {
            return "sources";
        }
    };
    struct UnitlessIds : Field<rl5::format::CompiledMetadataUnit,
                               decltype(rl5::format::CompiledMetadataUnit::unitlessIds),
                               &rl5::format::CompiledMetadataUnit::unitlessIds> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledMetadataUnit, unitlessIds);
        static constexpr const char* name() {
            return "unitlessIds";
        }
    };
    struct SlotTables : Field<rl5::format::CompiledMetadataUnit,
                              decltype(rl5::format::CompiledMetadataUnit::slotTables),
                              &rl5::format::CompiledMetadataUnit::slotTables> {
        static const std::size_t kOffset = offsetof(rl5::format::CompiledMetadataUnit, slotTables);
        static constexpr const char* name() {
            return "slotTables";
        }
    };
    using Fields = reflect::FieldList<Flags,
                                      TranslationPruningThreshold,
                                      RotationPruningThreshold,
                                      ScalePruningThreshold,
                                      RotationType,
                                      Padding,
                                      GuiMapping,
                                      Modules,
                                      Sources,
                                      UnitlessIds,
                                      SlotTables>;
};

}  // namespace n2io
