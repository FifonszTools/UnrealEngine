// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/modules/constraints/ConstraintsComputeUnit.h"
#include "riglogic5/types/AddressSpace.h"

#include <dna3/Schema.h>

#include <n2io/Reflection.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace format {

// One Constraints compute unit's tables as its compile left them, one array a table of rl5::ConstraintsCompiledTables in
// the order of its block; nothing the machine chose (the layout, convention, scales, kernels and pool buffer length are
// formed again). The neutrals and offsets are the floats the cook's toolchain decoded.
struct CompiledConstraintsUnit
    : n2io::UnitDef<units::compiledConstraints, n2io::rev(1, 0), n2io::rev(3, 0), n2io::Partitioned, n2io::Derived> {
    static constexpr const char* unitLabel() {
        return "compiledConstraints";
    }

    n2io::Array<CompiledSlotTable> slotTables;
    n2io::Array<CompiledSlotObject> slotObjects;
    n2io::Array<ConstraintsHierarchyJoint> hierarchy;
    n2io::Array<ConstraintsEntry> entries;
    n2io::Array<ConstraintsTarget> targets;
    n2io::Array<ConstraintsJoint> joints;
    n2io::Array<ConstraintsGroup> groups;
    n2io::Array<ConstraintsGroupJoint> groupJoints;
    n2io::Array<ConstraintsPathStep> steps;
    n2io::Array<std::uint32_t> groupEntries;

    using DependsOn = n2io::DependencyList<n2io::Dependency<dna3::format::TransformConstraintIdTableUnit, n2io::Same>,
                                           n2io::Dependency<dna3::format::DirectionConstraintIdTableUnit, n2io::Same>,
                                           n2io::Dependency<dna3::format::JointIdTableUnit, n2io::Same>,
                                           n2io::Dependency<CompiledMetadataUnit, n2io::Singular>>;
};

static_assert(sizeof(CompiledConstraintsUnit) == 160u && alignof(CompiledConstraintsUnit) == 8u,
              "the compiled Constraints unit is laid as it is");

}  // namespace format

}  // namespace rl5

namespace n2io {

template<>
struct Reflect<rl5::ConstraintsTransform> {
    using Record = rl5::ConstraintsTransform;

    struct Translation : Field<Record, decltype(Record::translation), &Record::translation> {
        static const std::size_t kOffset = offsetof(Record, translation);
        static constexpr const char* name() {
            return "translation";
        }
    };
    struct Rotation : Field<Record, decltype(Record::rotation), &Record::rotation> {
        static const std::size_t kOffset = offsetof(Record, rotation);
        static constexpr const char* name() {
            return "rotation";
        }
    };
    struct Scale : Field<Record, decltype(Record::scale), &Record::scale> {
        static const std::size_t kOffset = offsetof(Record, scale);
        static constexpr const char* name() {
            return "scale";
        }
    };
    using Fields = reflect::FieldList<Translation, Rotation, Scale>;
};

template<>
struct Reflect<rl5::ConstraintsHierarchyJoint> {
    using Record = rl5::ConstraintsHierarchyJoint;

    struct Parent : Field<Record, decltype(Record::parent), &Record::parent> {
        static const std::size_t kOffset = offsetof(Record, parent);
        static constexpr const char* name() {
            return "parent";
        }
    };
    struct Neutral : Field<Record, decltype(Record::neutral), &Record::neutral> {
        static const std::size_t kOffset = offsetof(Record, neutral);
        static constexpr const char* name() {
            return "neutral";
        }
    };
    using Fields = reflect::FieldList<Parent, Neutral>;
};

// `first` is the first slot of the joint's span of the layout's stride: the walk moves it alone.
template<>
struct Reflect<rl5::ConstraintsJoint> {
    using Record = rl5::ConstraintsJoint;

    struct First : Field<Record, decltype(Record::first), &Record::first>, rl5::format::SlotsOf<rl5::AddressSpace::Transform> {
        static const std::size_t kOffset = offsetof(Record, first);
        static constexpr const char* name() {
            return "first";
        }
    };
    struct Padding : Field<Record, decltype(Record::padding), &Record::padding> {
        static const std::size_t kOffset = offsetof(Record, padding);
        static constexpr const char* name() {
            return "padding";
        }
    };
    struct Neutral : Field<Record, decltype(Record::neutral), &Record::neutral> {
        static const std::size_t kOffset = offsetof(Record, neutral);
        static constexpr const char* name() {
            return "neutral";
        }
    };
    using Fields = reflect::FieldList<First, Padding, Neutral>;
};

template<>
struct Reflect<rl5::ConstraintsPathStep> {
    using Record = rl5::ConstraintsPathStep;

    struct Joint : Field<Record, decltype(Record::joint), &Record::joint> {
        static const std::size_t kOffset = offsetof(Record, joint);
        static constexpr const char* name() {
            return "joint";
        }
    };
    struct Inverse : Field<Record, decltype(Record::inverse), &Record::inverse> {
        static const std::size_t kOffset = offsetof(Record, inverse);
        static constexpr const char* name() {
            return "inverse";
        }
    };
    struct Padding : Field<Record, decltype(Record::padding), &Record::padding> {
        static const std::size_t kOffset = offsetof(Record, padding);
        static constexpr const char* name() {
            return "padding";
        }
    };
    using Fields = reflect::FieldList<Joint, Inverse, Padding>;
};

template<>
struct Reflect<rl5::ConstraintsTarget> {
    using Record = rl5::ConstraintsTarget;

    struct PathFirst : Field<Record, decltype(Record::pathFirst), &Record::pathFirst> {
        static const std::size_t kOffset = offsetof(Record, pathFirst);
        static constexpr const char* name() {
            return "pathFirst";
        }
    };
    struct NumPathSteps : Field<Record, decltype(Record::numPathSteps), &Record::numPathSteps> {
        static const std::size_t kOffset = offsetof(Record, numPathSteps);
        static constexpr const char* name() {
            return "numPathSteps";
        }
    };
    struct Weight : Field<Record, decltype(Record::weight), &Record::weight> {
        static const std::size_t kOffset = offsetof(Record, weight);
        static constexpr const char* name() {
            return "weight";
        }
    };
    struct WeightControl : Field<Record, decltype(Record::weightControl), &Record::weightControl>,
                           rl5::format::SlotsOf<rl5::AddressSpace::Control> {
        static const std::size_t kOffset = offsetof(Record, weightControl);
        static constexpr const char* name() {
            return "weightControl";
        }
    };
    struct Padding : Field<Record, decltype(Record::padding), &Record::padding> {
        static const std::size_t kOffset = offsetof(Record, padding);
        static constexpr const char* name() {
            return "padding";
        }
    };
    struct Offset : Field<Record, decltype(Record::offset), &Record::offset> {
        static const std::size_t kOffset = offsetof(Record, offset);
        static constexpr const char* name() {
            return "offset";
        }
    };
    using Fields = reflect::FieldList<PathFirst, NumPathSteps, Weight, WeightControl, Padding, Offset>;
};

template<>
struct Reflect<rl5::ConstraintsEntry> {
    using Record = rl5::ConstraintsEntry;

    struct Type : Field<Record, decltype(Record::type), &Record::type> {
        static const std::size_t kOffset = offsetof(Record, type);
        static constexpr const char* name() {
            return "type";
        }
    };
    struct Interpolation : Field<Record, decltype(Record::interpolation), &Record::interpolation> {
        static const std::size_t kOffset = offsetof(Record, interpolation);
        static constexpr const char* name() {
            return "interpolation";
        }
    };
    struct UpMode : Field<Record, decltype(Record::upMode), &Record::upMode> {
        static const std::size_t kOffset = offsetof(Record, upMode);
        static constexpr const char* name() {
            return "upMode";
        }
    };
    struct Padding : Field<Record, decltype(Record::padding), &Record::padding> {
        static const std::size_t kOffset = offsetof(Record, padding);
        static constexpr const char* name() {
            return "padding";
        }
    };
    struct TargetsFirst : Field<Record, decltype(Record::targetsFirst), &Record::targetsFirst> {
        static const std::size_t kOffset = offsetof(Record, targetsFirst);
        static constexpr const char* name() {
            return "targetsFirst";
        }
    };
    struct NumTargets : Field<Record, decltype(Record::numTargets), &Record::numTargets> {
        static const std::size_t kOffset = offsetof(Record, numTargets);
        static constexpr const char* name() {
            return "numTargets";
        }
    };
    struct UpPathFirst : Field<Record, decltype(Record::upPathFirst), &Record::upPathFirst> {
        static const std::size_t kOffset = offsetof(Record, upPathFirst);
        static constexpr const char* name() {
            return "upPathFirst";
        }
    };
    struct NumUpPathSteps : Field<Record, decltype(Record::numUpPathSteps), &Record::numUpPathSteps> {
        static const std::size_t kOffset = offsetof(Record, numUpPathSteps);
        static constexpr const char* name() {
            return "numUpPathSteps";
        }
    };
    struct Constrained : Field<Record, decltype(Record::constrained), &Record::constrained> {
        static const std::size_t kOffset = offsetof(Record, constrained);
        static constexpr const char* name() {
            return "constrained";
        }
    };
    struct Writes : Field<Record, decltype(Record::writes), &Record::writes>, rl5::format::SlotsOf<rl5::AddressSpace::Transform> {
        static const std::size_t kOffset = offsetof(Record, writes);
        static constexpr const char* name() {
            return "writes";
        }
    };
    struct ConstrainedTranslation : Field<Record, decltype(Record::constrainedTranslation), &Record::constrainedTranslation>,
                                    rl5::format::SlotsOf<rl5::AddressSpace::Transform> {
        static const std::size_t kOffset = offsetof(Record, constrainedTranslation);
        static constexpr const char* name() {
            return "constrainedTranslation";
        }
    };
    struct WritesTranslation : Field<Record, decltype(Record::writesTranslation), &Record::writesTranslation> {
        static const std::size_t kOffset = offsetof(Record, writesTranslation);
        static constexpr const char* name() {
            return "writesTranslation";
        }
    };
    struct WritesRotation : Field<Record, decltype(Record::writesRotation), &Record::writesRotation> {
        static const std::size_t kOffset = offsetof(Record, writesRotation);
        static constexpr const char* name() {
            return "writesRotation";
        }
    };
    struct Neutral : Field<Record, decltype(Record::neutral), &Record::neutral> {
        static const std::size_t kOffset = offsetof(Record, neutral);
        static constexpr const char* name() {
            return "neutral";
        }
    };
    struct Offset : Field<Record, decltype(Record::offset), &Record::offset> {
        static const std::size_t kOffset = offsetof(Record, offset);
        static constexpr const char* name() {
            return "offset";
        }
    };
    struct AimBasis : Field<Record, decltype(Record::aimBasis), &Record::aimBasis> {
        static const std::size_t kOffset = offsetof(Record, aimBasis);
        static constexpr const char* name() {
            return "aimBasis";
        }
    };
    struct WorldUp : Field<Record, decltype(Record::worldUp), &Record::worldUp> {
        static const std::size_t kOffset = offsetof(Record, worldUp);
        static constexpr const char* name() {
            return "worldUp";
        }
    };
    using Fields = reflect::FieldList<Type,
                                      Interpolation,
                                      UpMode,
                                      Padding,
                                      TargetsFirst,
                                      NumTargets,
                                      UpPathFirst,
                                      NumUpPathSteps,
                                      Constrained,
                                      Writes,
                                      ConstrainedTranslation,
                                      WritesTranslation,
                                      WritesRotation,
                                      Neutral,
                                      Offset,
                                      AimBasis,
                                      WorldUp>;
};

template<>
struct Reflect<rl5::ConstraintsGroupJoint> {
    using Record = rl5::ConstraintsGroupJoint;

    struct Joint : Field<Record, decltype(Record::joint), &Record::joint> {
        static const std::size_t kOffset = offsetof(Record, joint);
        static constexpr const char* name() {
            return "joint";
        }
    };
    struct ListedBy : Field<Record, decltype(Record::listedBy), &Record::listedBy> {
        static const std::size_t kOffset = offsetof(Record, listedBy);
        static constexpr const char* name() {
            return "listedBy";
        }
    };
    using Fields = reflect::FieldList<Joint, ListedBy>;
};

template<>
struct Reflect<rl5::ConstraintsGroup> {
    using Record = rl5::ConstraintsGroup;

    struct EntriesFirst : Field<Record, decltype(Record::entriesFirst), &Record::entriesFirst> {
        static const std::size_t kOffset = offsetof(Record, entriesFirst);
        static constexpr const char* name() {
            return "entriesFirst";
        }
    };
    struct NumEntries : Field<Record, decltype(Record::numEntries), &Record::numEntries> {
        static const std::size_t kOffset = offsetof(Record, numEntries);
        static constexpr const char* name() {
            return "numEntries";
        }
    };
    struct JointsFirst : Field<Record, decltype(Record::jointsFirst), &Record::jointsFirst> {
        static const std::size_t kOffset = offsetof(Record, jointsFirst);
        static constexpr const char* name() {
            return "jointsFirst";
        }
    };
    struct NumJoints : Field<Record, decltype(Record::numJoints), &Record::numJoints> {
        static const std::size_t kOffset = offsetof(Record, numJoints);
        static constexpr const char* name() {
            return "numJoints";
        }
    };
    using Fields = reflect::FieldList<EntriesFirst, NumEntries, JointsFirst, NumJoints>;
};

template<>
struct Reflect<rl5::format::CompiledConstraintsUnit> {
    using Unit = rl5::format::CompiledConstraintsUnit;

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
    struct Hierarchy : Field<Unit, decltype(Unit::hierarchy), &Unit::hierarchy> {
        static const std::size_t kOffset = offsetof(Unit, hierarchy);
        static constexpr const char* name() {
            return "hierarchy";
        }
    };
    struct Entries : Field<Unit, decltype(Unit::entries), &Unit::entries> {
        static const std::size_t kOffset = offsetof(Unit, entries);
        static constexpr const char* name() {
            return "entries";
        }
    };
    struct Targets : Field<Unit, decltype(Unit::targets), &Unit::targets> {
        static const std::size_t kOffset = offsetof(Unit, targets);
        static constexpr const char* name() {
            return "targets";
        }
    };
    struct Joints : Field<Unit, decltype(Unit::joints), &Unit::joints> {
        static const std::size_t kOffset = offsetof(Unit, joints);
        static constexpr const char* name() {
            return "joints";
        }
    };
    struct Groups : Field<Unit, decltype(Unit::groups), &Unit::groups> {
        static const std::size_t kOffset = offsetof(Unit, groups);
        static constexpr const char* name() {
            return "groups";
        }
    };
    struct GroupJoints : Field<Unit, decltype(Unit::groupJoints), &Unit::groupJoints> {
        static const std::size_t kOffset = offsetof(Unit, groupJoints);
        static constexpr const char* name() {
            return "groupJoints";
        }
    };
    struct Steps : Field<Unit, decltype(Unit::steps), &Unit::steps> {
        static const std::size_t kOffset = offsetof(Unit, steps);
        static constexpr const char* name() {
            return "steps";
        }
    };
    struct GroupEntries : Field<Unit, decltype(Unit::groupEntries), &Unit::groupEntries> {
        static const std::size_t kOffset = offsetof(Unit, groupEntries);
        static constexpr const char* name() {
            return "groupEntries";
        }
    };
    using Fields = reflect::
        FieldList<SlotTables, SlotObjects, Hierarchy, Entries, Targets, Joints, Groups, GroupJoints, Steps, GroupEntries>;
};

}  // namespace n2io
