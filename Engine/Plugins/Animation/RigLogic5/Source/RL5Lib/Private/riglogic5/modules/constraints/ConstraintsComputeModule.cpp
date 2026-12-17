// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/constraints/ConstraintsComputeModule.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledConstraintsUnit.h"
#include "riglogic5/compiledunits/CompiledTables.h"
#include "riglogic5/modules/constraints/ConstraintsComputeState.h"
#include "riglogic5/modules/constraints/ConstraintsComputeUnit.h"
#include "riglogic5/modules/constraints/ConstraintsKernels.h"
#include "riglogic5/modules/constraints/ConstraintsSource.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/riglogic/Slots.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/JointAttributes.h"
#include "riglogic5/utils/Macros.h"

#include <dna3/DNA.h>
#include <dna3/LODSets.h>
#include <dna3/Views.h>
#include <n2io/Macros.h>
#include <tdm/Computations.h>
#include <tdm/Quat.h>
#include <tdm/Types.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>

namespace rl5 {

namespace {

// A stored offset record as the transform it is; the scale field is unread.
ConstraintsTransform transformOf(const dna3::TransformOffset& offset) {
    ConstraintsTransform transform = identityTransform();
    store(offset.translation, &transform.translation);
    store(unitQuaternionOf(offset.rotation), &transform.rotation);
    return transform;
}

// The joints a compile names, each read once: what a coarser Constraints unit `published` holds kept of it, else
// from a Ready jointIdTable unit the LOD reads. The parent of a root is the root itself.
struct Hierarchy {
    const ResidentUnits* resident;
    const Ports* ports;
    ModuleUnits published;
    n2io::UnitId unitId;
    TrackedTables tables;
    Vector<ConstraintsJointColumns> columns;
    Vector<PersistentId> ids;
    Vector<PersistentId> parents;
    Vector<ConstraintsTransform> neutrals;
    Vector<std::uint32_t> unitIndex;
    UnorderedMap<PersistentId, std::uint32_t> indexOf;
    EulerConvention convention;
    float angleScale;

    Hierarchy(const Fragment& fragment,
              const ResidentUnits& resident_,
              const Ports* ports_,
              const ModuleUnits& published_,
              n2io::UnitId unitId_,
              const EulerConvention& convention_,
              float angleScale_,
              MemoryResource* memRes) :
        resident{&resident_},
        ports{ports_},
        published{published_},
        unitId{unitId_},
        tables{memRes},
        columns{memRes},
        ids{memRes},
        parents{memRes},
        neutrals{memRes},
        unitIndex{memRes},
        indexOf{memRes},
        convention{convention_},
        angleScale{angleScale_} {
        tables.track(fragment, resident_, dna3::objects::Joint, unitId);
        columns.resize(tables.ids.size());
    }

    // The index of `joint`, read on first sight; kNoConstraintJoint for a joint neither kept nor held by a Ready unit
    // the LOD reads.
    std::uint32_t index(const Fragment& fragment, PersistentId joint) {
        const auto found = indexOf.find(joint);
        if (found != indexOf.end()) {
            return found->second;
        }
        const ConstraintsHierarchyJoint* kept = keptOf(joint);
        ConstraintsHierarchyJoint read{};
        if (kept != nullptr) {
            read = *kept;
        } else {
            n2io::LengthType slot = n2io::kInvalidSlot;
            const std::size_t table = tables.find(joint, &slot);
            if (table >= tables.ids.size()) {
                return kNoConstraintJoint;
            }
            if (columns[table].ids.size() == 0ul) {
                columns[table] = jointColumnsOf(fragment, tables.units[table]);
            }
            // n2io lengths are 64-bit where size_t may not be.
            N2IO_IGNORE_USELESS_CAST_PUSH
            read = readConstraintsJoint(columns[table], static_cast<std::size_t>(slot), convention, angleScale);
            N2IO_IGNORE_USELESS_CAST_POP
        }
        const auto index = static_cast<std::uint32_t>(ids.size());
        ids.push_back(joint);
        parents.push_back(read.parent);
        neutrals.push_back(read.neutral);
        unitIndex.push_back(kNoConstraintJoint);
        indexOf.emplace(joint, index);
        return index;
    }

    // The joint as the unit of another chunk whose stated set holds every LOD of this chunk's kept it, found by its
    // Transform slot in the span of the unit's jointIdTable; null where none did, as for a joint whose slot another
    // table assigned.
    const ConstraintsHierarchyJoint* keptOf(PersistentId joint) const {
        const Slot slot = ports->slotOf(AddressSpace::Transform, joint);
        const dna3::LODSets sets = resident->sets();
        const dna3::LODSet own = resident->setOf(unitId);
        for (n2io::UnitId id = 0u; (slot != kInvalidSlot) && (id < published.chunks.size()); ++id) {
            dna3::LODSet set{};
            const bool holds = (id != unitId) && sets.setOf(id, &set) && holdsEvery(set, own);
            const ConstraintsComputeUnit* coarser =
                holds ? static_cast<const ConstraintsComputeUnit*>(published.at(published.unitType, id)) : nullptr;
            const bool held = (coarser != nullptr) && (coarser->hierarchy.size() != 0ul);
            const Slot slotBase = held ? ports->slotBaseOf(AddressSpace::Transform, dna3::objects::Joint, id) : kInvalidSlot;
            if ((slotBase == kInvalidSlot) || (slot < slotBase)) {
                continue;
            }
            const auto at = static_cast<std::size_t>((slot - slotBase) / coarser->layout.stride);
            if (at < coarser->hierarchy.size()) {
                return &coarser->hierarchy[at];
            }
        }
        return nullptr;
    }

    // Why a joint has no index: NotResident while a jointIdTable unit the chunk reads is listed, not loaded and not
    // kept, else UnknownObject.
    Status unknown() const {
        constexpr UnitType kJoints[] = {dna3::units::jointIdTable};
        const dna3::LODSets sets = resident->sets();
        const dna3::LODSet own = resident->setOf(unitId);
        for (n2io::UnitId id = 0u; id < sets.numChunks(); ++id) {
            dna3::LODSet set{};
            if ((id != unitId) && !(sets.setOf(id, &set) && holdsEvery(set, own))) {
                continue;
            }
            const ConstraintsComputeUnit* coarser =
                (id != unitId) ? static_cast<const ConstraintsComputeUnit*>(published.at(published.unitType, id)) : nullptr;
            if (((coarser == nullptr) || (coarser->hierarchy.size() == 0ul)) && !resident->unitsReadable(kJoints, id)) {
                return Status::NotResident;
            }
        }
        return Status::UnknownObject;
    }

    // The chain from `joint` up to and including the root, each a hierarchy index. `unknown` at a joint without
    // an index, whichever joint of an entry led to it: the constrained one, its parent, a target or the up object,
    // and every ancestor of theirs. ModuleRefused at a chain longer than the joints indexed (a hierarchy cycle, which
    // no well-formed fragment holds).
    Status chainOf(const Fragment& fragment, PersistentId joint, Vector<std::uint32_t>* chain) {
        chain->clear();
        for (;;) {
            const std::uint32_t j = index(fragment, joint);
            if (j == kNoConstraintJoint) {
                return unknown();
            }
            chain->push_back(j);
            if (chain->size() > ids.size()) {
                return Status::ModuleRefused;
            }
            if (parents[j] == joint) {
                return Status::Ok;
            }
            joint = parents[j];
        }
    }
};

// The unit's tables as compile builds them, each laid in the unit's block once every length is known.
struct TablesBuild {
    Vector<ConstraintsEntry> entries;
    Vector<ConstraintsTarget> targets;
    Vector<ConstraintsJoint> joints;
    Vector<ConstraintsGroup> groups;
    Vector<ConstraintsGroupJoint> groupJoints;
    Vector<ConstraintsPathStep> steps;
    Vector<std::uint32_t> groupEntries;

    explicit TablesBuild(MemoryResource* memRes) :
        entries{memRes},
        targets{memRes},
        joints{memRes},
        groups{memRes},
        groupJoints{memRes},
        steps{memRes},
        groupEntries{memRes} {
    }

    // Gives the tables' memory back once the block holds them: the compile's peak holds no table twice past that.
    void release() {
        Vector<ConstraintsEntry>{entries.get_allocator()}.swap(entries);
        Vector<ConstraintsTarget>{targets.get_allocator()}.swap(targets);
        Vector<ConstraintsJoint>{joints.get_allocator()}.swap(joints);
        Vector<ConstraintsGroup>{groups.get_allocator()}.swap(groups);
        Vector<ConstraintsGroupJoint>{groupJoints.get_allocator()}.swap(groupJoints);
        Vector<ConstraintsPathStep>{steps.get_allocator()}.swap(steps);
        Vector<std::uint32_t>{groupEntries.get_allocator()}.swap(groupEntries);
    }
};

// `built` as the block's array `view`, which holds its length.
template<typename T>
void layInto(const Vector<T>& built, ArrayView<T> view) {
    std::copy(built.begin(), built.begin() + static_cast<std::ptrdiff_t>(view.size()), view.begin());
}

// The unit's block: `tables`, and the first `kept` joints of the jointIdTable unit at the unit's id; none where both
// are empty. A table longer than a Lengths field holds is refused, before the block is allocated.
Result layTables(const Fragment& fragment, std::uint32_t kept, const TablesBuild& tables, ConstraintsComputeUnit* unit) {
    ConstraintsCompiledTables::Lengths lengths{};
    lengths.hierarchy = kept;
    const bool held = asLength(tables.entries.size(), &lengths.entries) && asLength(tables.targets.size(), &lengths.targets) &&
                      asLength(tables.joints.size(), &lengths.joints) && asLength(tables.groups.size(), &lengths.groups) &&
                      asLength(tables.groupJoints.size(), &lengths.groupJoints) &&
                      asLength(tables.steps.size(), &lengths.steps) &&
                      asLength(tables.groupEntries.size(), &lengths.groupEntries);
    if (!held) {
        return Status::ModuleRefused;
    }
    if ((kept == 0u) && tables.entries.empty()) {
        return Status::Ok;
    }
    const Result allocated = unit->allocate(unit->memRes, lengths);
    if (!allocated) {
        return allocated;
    }
    if (kept != 0u) {
        readConstraintsJoints(fragment, unit->unit, unit->hierarchy);
    }
    layInto(tables.entries, unit->entries);
    layInto(tables.targets, unit->targets);
    layInto(tables.joints, unit->joints);
    layInto(tables.groups, unit->groups);
    layInto(tables.groupJoints, unit->groupJoints);
    layInto(tables.steps, unit->steps);
    layInto(tables.groupEntries, unit->groupEntries);
    return Status::Ok;
}

N2IO_IGNORE_USELESS_CAST_PUSH

// The entry's write slots per layout attribute from its attribute list, and the kinds it writes. A scale attribute,
// which no solve produces, and a tag naming no attribute (Invalid, or past the enum), which has no slot in
// `writes`, are refused, `data` the entry's ordinal.
Result formWrites(const TransformLayout& layout,
                  n2io::Buffer<const JointAttribute> attributes,
                  std::uint32_t ordinal,
                  ConstraintsEntry* entry) {
    for (Slot& slot : entry->writes) {
        slot = kInvalidSlot;
    }
    entry->writesTranslation = 0u;
    entry->writesRotation = 0u;
    const bool quaternions = (layout.rotationType == RotationType::Quaternions);
    for (n2io::LengthType k = 0u; k < attributes.length(); ++k) {
        const JointAttribute attribute = attributes[k];
        if (isRotationFamily(attribute)) {
            entry->writesRotation = 1u;
            const bool sameFamily = (isQuaternionFamily(attribute) == quaternions);
            if (sameFamily && !quaternions) {
                entry->writes[static_cast<std::size_t>(layout.rotationOffset) + componentOf(attribute)] = 0u;
            } else {
                for (Slot c = 0u; c < layout.rotationSpan; ++c) {
                    entry->writes[static_cast<std::size_t>(layout.rotationOffset) + c] = 0u;
                }
            }
            continue;
        }
        if ((attribute < JointAttribute::TranslationX) || (attribute > JointAttribute::TranslationZ)) {
            return Result{Status::ModuleRefused, ordinal};
        }
        entry->writes[layout.attributeOffset(attribute)] = 0u;
        entry->writesTranslation = 1u;
    }
    return Status::Ok;
}

// What compile builds beside the tables, one element an entry or target in source order.
struct EntriesBuild {
    Vector<EntryBuild> builds;
    Vector<PersistentId> weightControls;
    Vector<dna3::OffsetSource> offsetSources;

    explicit EntriesBuild(MemoryResource* memRes) :
        builds{memRes},
        weightControls{memRes},
        offsetSources{memRes} {
    }
};

// The one walk over the entries of `source`, their targets and their paths, in source order, the first refusal
// returned; what it walks goes to a sink, CountSink or FormSink, so the steps counted are the steps built.
struct EntriesWalk {
    const Fragment* fragment;
    const ConstraintsSource* source;
    const TransformLayout* layout;
    Hierarchy* hierarchy;
    // The constrained joint's parent up to the root, empty for a root's child.
    Vector<std::uint32_t> frameChain;
    // The previous path's chain, complete: a joint repeated walks its chain once.
    Vector<std::uint32_t> targetChain;
};

// The steps a walk takes, counted in 64 bits: a count a 32-bit step index may not hold.
struct CountSink {
    std::uint64_t numSteps;

    std::uint64_t stepsOffset() const {
        return numSteps;
    }

    std::uint32_t targetsOffset() const {
        return 0u;
    }

    void addPath(const Vector<std::uint32_t>& targetChain, const Vector<std::uint32_t>& frameChain, std::size_t shared) {
        numSteps += (targetChain.size() - shared) + (frameChain.size() - shared);
    }

    void addTarget(const ConstraintsTarget& /*unused*/, PersistentId /*unused*/) {
    }

    void addEntry(const ConstraintsEntry& /*unused*/, const EntryBuild& /*unused*/, dna3::OffsetSource /*unused*/) {
    }
};

// What a walk takes, appended to `tables` and `built`.
struct FormSink {
    TablesBuild* tables;
    EntriesBuild* built;

    std::uint64_t stepsOffset() const {
        return tables->steps.size();
    }

    std::uint32_t targetsOffset() const {
        return static_cast<std::uint32_t>(tables->targets.size());
    }

    // Forward steps from the path's joint up to the deepest common ancestor, exclusive, then inverse steps from the
    // ancestor's child on the frame's side down to the frame joint.
    void addPath(const Vector<std::uint32_t>& targetChain, const Vector<std::uint32_t>& frameChain, std::size_t shared) {
        // Held once a path: a push may alias the table pointer and the chains' storage, which would reload at every step.
        Vector<ConstraintsPathStep>& steps = tables->steps;
        const std::uint32_t* forward = targetChain.data();
        const std::size_t numForward = targetChain.size() - shared;
        for (std::size_t k = 0ul; k < numForward; ++k) {
            steps.push_back(ConstraintsPathStep{forward[k], 0u, {}});
        }
        const std::uint32_t* inverse = frameChain.data();
        for (std::size_t k = frameChain.size() - shared; k-- > 0ul;) {
            steps.push_back(ConstraintsPathStep{inverse[k], 1u, {}});
        }
    }

    void addTarget(const ConstraintsTarget& target, PersistentId weightControl) {
        tables->targets.push_back(target);
        built->weightControls.push_back(weightControl);
    }

    void addEntry(const ConstraintsEntry& entry, const EntryBuild& build, dna3::OffsetSource offsetSource) {
        built->builds.push_back(build);
        built->offsetSources.push_back(offsetSource);
        tables->entries.push_back(entry);
    }
};

// The path from the frame of `walk->frameChain` to `joint`, handed to `sink` with the ancestors its two chains share.
// One path is shorter than the joints indexed, which a 32-bit index numbers.
template<typename TSink>
Status walkPath(EntriesWalk* walk, PersistentId joint, TSink* sink) {
    Hierarchy* hierarchy = walk->hierarchy;
    Vector<std::uint32_t>& targetChain = walk->targetChain;
    const bool held = !targetChain.empty() && (hierarchy->ids[targetChain.front()] == joint);
    const Status chained = held ? Status::Ok : hierarchy->chainOf(*walk->fragment, joint, &targetChain);
    if (chained != Status::Ok) {
        return chained;
    }
    const Vector<std::uint32_t>& frameChain = walk->frameChain;
    // Chains end at the root; the common tail's length is the ancestors both share.
    std::size_t shared = 0ul;
    while ((shared < targetChain.size()) && (shared < frameChain.size()) &&
           (targetChain[targetChain.size() - 1ul - shared] == frameChain[frameChain.size() - 1ul - shared])) {
        ++shared;
    }
    sink->addPath(targetChain, frameChain, shared);
    return Status::Ok;
}

template<typename TSink>
Status walkTargets(EntriesWalk* walk, const ConstraintEntrySource& authored, TSink* sink) {
    for (std::uint32_t i = 0u; i < authored.numTargets; ++i) {
        const ConstraintTargetSource& authoredTarget = walk->source->targets[authored.targetsFirst + i];
        ConstraintsTarget target{};
        target.weight = authoredTarget.weight;
        target.weightControl = kInvalidSlot;
        target.offset = authored.aim ? identityTransform() : transformOf(authoredTarget.offset);
        target.pathFirst = static_cast<std::uint32_t>(sink->stepsOffset());
        const Status pathed = walkPath(walk, authoredTarget.joint, sink);
        if (pathed != Status::Ok) {
            return pathed;
        }
        target.numPathSteps = static_cast<std::uint32_t>(sink->stepsOffset()) - target.pathFirst;
        sink->addTarget(target, authoredTarget.weightControl);
    }
    return Status::Ok;
}

// The entry's fields `authored` states alone; the walk sets its writes, its neutral and its paths.
ConstraintsEntry entryOf(const ConstraintEntrySource& authored) {
    ConstraintsEntry entry{};
    entry.type = authored.aim ? ConstraintKind::Aim : ConstraintKind::Transform;
    for (Slot& slot : entry.constrainedTranslation) {
        slot = kInvalidSlot;
    }
    entry.interpolation = authored.interpolation;
    entry.upMode = authored.upMode;
    entry.constrained = kNoConstraintJoint;
    entry.offset = transformOf(authored.offset);
    if (!authored.aim) {
        return entry;
    }
    const tdm::fvec3 aim = authored.aimVector / tdm::length(authored.aimVector);
    tdm::fvec3 up = authored.upVector - aim * tdm::dot(authored.upVector, aim);
    up = up / tdm::length(up);
    store(aim, &entry.aimBasis[0]);
    store(up, &entry.aimBasis[1]);
    store(tdm::cross(aim, up), &entry.aimBasis[2]);
    store(authored.worldUpVector, &entry.worldUp);
    // The aim's translation is its own joint's, read as such and never a path.
    store(tdm::fvec3{}, &entry.offset.translation);
    return entry;
}

// The hierarchy index of `constrained`, `*joint`, and its parent frame's chain into `walk->frameChain`: the parent up
// to the root; a root's parent is itself and its frame the root's.
Status frameOf(EntriesWalk* walk, PersistentId constrained, std::uint32_t* joint) {
    Hierarchy* hierarchy = walk->hierarchy;
    *joint = hierarchy->index(*walk->fragment, constrained);
    if (*joint == kNoConstraintJoint) {
        return hierarchy->unknown();
    }
    const PersistentId parent = hierarchy->parents[*joint];
    walk->frameChain.clear();
    return (parent == constrained) ? Status::Ok : hierarchy->chainOf(*walk->fragment, parent, &walk->frameChain);
}

template<typename TSink>
Result walkEntry(EntriesWalk* walk, std::uint32_t s, TSink* sink) {
    const ConstraintEntrySource& authored = walk->source->entries[s];
    ConstraintsEntry entry = entryOf(authored);
    const Result writes = formWrites(*walk->layout, authored.attributes, s, &entry);
    if (!writes) {
        return writes;
    }
    EntryBuild build{};
    build.source = s;
    build.constrained = authored.constrained;
    const Status framed = frameOf(walk, authored.constrained, &build.constrainedJoint);
    if (framed != Status::Ok) {
        return framed;
    }
    entry.neutral = walk->hierarchy->neutrals[build.constrainedJoint];
    build.stepsOffset = static_cast<std::uint32_t>(sink->stepsOffset());
    entry.targetsFirst = sink->targetsOffset();
    entry.numTargets = authored.numTargets;
    const Status targeted = walkTargets(walk, authored, sink);
    if (targeted != Status::Ok) {
        return targeted;
    }
    const bool upPath = authored.aim && ((authored.upMode == dna3::WorldUpMode::Object) ||
                                         (authored.upMode == dna3::WorldUpMode::ObjectRotation));
    if (upPath) {
        entry.upPathFirst = static_cast<std::uint32_t>(sink->stepsOffset());
        const Status pathed = walkPath(walk, authored.upObject, sink);
        if (pathed != Status::Ok) {
            return pathed;
        }
        entry.numUpPathSteps = static_cast<std::uint32_t>(sink->stepsOffset()) - entry.upPathFirst;
    }
    build.numSteps = static_cast<std::uint32_t>(sink->stepsOffset()) - build.stepsOffset;
    sink->addEntry(entry, build, authored.offsetSource);
    return Status::Ok;
}

template<typename TSink>
Result walkEntries(EntriesWalk* walk, TSink* sink) {
    const auto numEntries = static_cast<std::uint32_t>(walk->source->entries.size());
    for (std::uint32_t s = 0u; s < numEntries; ++s) {
        const Result walked = walkEntry(walk, s, sink);
        if (!walked) {
            return walked;
        }
    }
    return Status::Ok;
}

// The steps of the walk's entries, `*numSteps`, nothing built.
Result countSteps(EntriesWalk* walk, std::uint64_t* numSteps) {
    CountSink sink{0u};
    const Result walked = walkEntries(walk, &sink);
    *numSteps = sink.numSteps;
    return walked;
}

// The walk's entries with their targets and paths into `tables` and `built`.
Result formEntries(EntriesWalk* walk, TablesBuild* tables, EntriesBuild* built) {
    FormSink sink{tables, built};
    return walkEntries(walk, &sink);
}

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace

ConstraintsDependencies::ConstraintsDependencies(MemoryResource* memRes) :
    writerOffsets{memRes},
    writers{memRes},
    readerOffsets{memRes},
    readers{memRes},
    readsOwn{memRes} {
}

namespace {

// `offsets` of the lists `numOf` sizes, `numOf` cleared to count each list's fill.
void layLists(Vector<std::uint32_t>* offsets, Vector<std::uint32_t>* numOf) {
    std::uint32_t laid = 0u;
    for (std::size_t j = 0ul; j < numOf->size(); ++j) {
        (*offsets)[j] = laid;
        laid += (*numOf)[j];
        (*numOf)[j] = 0u;
    }
    offsets->back() = laid;
}

// Each joint's readers once: `visit(j, e)` at entry e's first step through j, entries in ordinal order.
template<typename TVisit>
void forEachRead(ConstArrayView<EntryBuild> builds,
                 ConstArrayView<ConstraintsPathStep> steps,
                 Vector<std::uint32_t>* lastReader,
                 TVisit visit) {
    std::fill(lastReader->begin(), lastReader->end(), kNoConstraintJoint);
    for (std::uint32_t e = 0u; e < builds.size(); ++e) {
        for (std::uint32_t k = 0u; k < builds[e].numSteps; ++k) {
            const std::uint32_t j = steps[builds[e].stepsOffset + k].joint;
            if ((*lastReader)[j] != e) {
                (*lastReader)[j] = e;
                visit(j, e);
            }
        }
    }
}

}  // namespace

ConstraintsDependencies dependenciesOf(ConstArrayView<EntryBuild> builds,
                                       ConstArrayView<ConstraintsPathStep> steps,
                                       std::size_t numJoints,
                                       MemoryResource* memRes) {
    ConstraintsDependencies dependencies{memRes};
    dependencies.writerOffsets.resize(numJoints + 1ul);
    dependencies.readerOffsets.resize(numJoints + 1ul);
    dependencies.writers.resize(builds.size());
    dependencies.readsOwn.resize(builds.size(), std::uint8_t{0u});
    Vector<std::uint32_t> numOf{numJoints, 0u, memRes};
    for (const EntryBuild& build : builds) {
        ++numOf[build.constrainedJoint];
    }
    layLists(&dependencies.writerOffsets, &numOf);
    for (std::uint32_t e = 0u; e < builds.size(); ++e) {
        const std::uint32_t j = builds[e].constrainedJoint;
        dependencies.writers[dependencies.writerOffsets[j] + numOf[j]++] = e;
    }
    std::fill(numOf.begin(), numOf.end(), 0u);
    Vector<std::uint32_t> lastReader{numJoints, kNoConstraintJoint, memRes};
    std::size_t numReaders = 0ul;
    forEachRead(builds, steps, &lastReader, [&numOf, &numReaders](std::uint32_t j, std::uint32_t) {
        ++numOf[j];
        ++numReaders;
    });
    layLists(&dependencies.readerOffsets, &numOf);
    dependencies.readers.resize(numReaders);
    forEachRead(builds, steps, &lastReader, [&dependencies, &numOf, builds](std::uint32_t j, std::uint32_t e) {
        dependencies.readers[dependencies.readerOffsets[j] + numOf[j]++] = e;
        dependencies.readsOwn[e] = static_cast<std::uint8_t>(dependencies.readsOwn[e] | (j == builds[e].constrainedJoint));
    });
    return dependencies;
}

namespace {

// Whether `writer` writes what aim `reader` reads of its own joint without a path through it: the translation of
// the joint both constrain.
bool writesAimsOwn(const ConstraintsDependencies& dependencies,
                   ConstArrayView<ConstraintsEntry> entries,
                   std::uint32_t writer,
                   std::uint32_t reader) {
    return (writer != reader) && (entries[reader].type == ConstraintKind::Aim) && (dependencies.readsOwn[reader] == 0u) &&
           (entries[writer].writesTranslation != 0u);
}

// `visit(r)` for each entry r reading what `w` writes: each reader of w's joint once, then the aims of that joint
// writesAimsOwn names.
template<typename TVisit>
void forEachReaderOf(const ConstraintsDependencies& dependencies,
                     ConstArrayView<EntryBuild> builds,
                     ConstArrayView<ConstraintsEntry> entries,
                     std::uint32_t w,
                     TVisit visit) {
    const std::uint32_t j = builds[w].constrainedJoint;
    for (std::uint32_t i = dependencies.readerOffsets[j]; i < dependencies.readerOffsets[j + 1ul]; ++i) {
        visit(dependencies.readers[i]);
    }
    for (std::uint32_t i = dependencies.writerOffsets[j]; i < dependencies.writerOffsets[j + 1ul]; ++i) {
        if (writesAimsOwn(dependencies, entries, w, dependencies.writers[i])) {
            visit(dependencies.writers[i]);
        }
    }
}

}  // namespace

bool orderEntries(const ConstraintsDependencies& dependencies,
                  ConstArrayView<EntryBuild> builds,
                  ConstArrayView<ConstraintsEntry> entries,
                  Vector<std::uint32_t>* order,
                  MemoryResource* memRes) {
    const std::size_t numEntries = builds.size();
    Vector<std::uint32_t> pending{numEntries, 0u, memRes};
    for (std::uint32_t w = 0u; w < numEntries; ++w) {
        forEachReaderOf(dependencies, builds, entries, w, [&pending](std::uint32_t r) { ++pending[r]; });
    }
    // A min-heap of the ready entries.
    Vector<std::uint32_t> ready{memRes};
    const std::greater<std::uint32_t> later{};
    for (std::uint32_t e = 0u; e < numEntries; ++e) {
        if (pending[e] == 0u) {
            ready.push_back(e);
        }
    }
    order->clear();
    order->reserve(numEntries);
    while (!ready.empty()) {
        std::pop_heap(ready.begin(), ready.end(), later);
        const std::uint32_t next = ready.back();
        ready.pop_back();
        order->push_back(next);
        forEachReaderOf(dependencies, builds, entries, next, [&pending, &ready, later](std::uint32_t r) {
            if (--pending[r] == 0u) {
                ready.push_back(r);
                std::push_heap(ready.begin(), ready.end(), later);
            }
        });
    }
    return order->size() == numEntries;
}

namespace {

// The offsets `offsetSources` asks the module to derive, written over that column's stored cells, which enter
// neither derivation; the other column stays as stored:
//
//   Stored                 neither
//   BindPoseTargetOffsets  targets[i].offset        = constraints::neutral's `targetOffsets[i]`
//   any other value        entry.offset.translation = entry.neutral.translation - result.translation
//                          entry.offset.rotation    = conjugate(result.rotation) * entry.neutral.rotation
//                          `result` constraints::neutral's
//
// `scratch` is compile's, made at the first entry deriving and handed to constraints::neutral for each.
void deriveOffsets(std::uint32_t e,
                   std::uint32_t group,
                   dna3::OffsetSource source,
                   ConstraintsComputeUnit* unit,
                   AlignedVector<float>* scratch,
                   MemoryResource* memRes) {
    ConstraintsEntry* entry = &unit->entries[e];
    if (source == dna3::OffsetSource::Stored) {
        return;
    }
    if (scratch->empty()) {
        scratch->resize(lengthOf<float>(unit->scratchLength / unit->kernels->laneWidth), 0.0f);
    }
    if (source == dna3::OffsetSource::BindPoseTargetOffsets) {
        Vector<ConstraintsTransform> targetOffsets{memRes};
        targetOffsets.resize(entry->numTargets, identityTransform());
        constraints::neutral(*unit, group, e, targetOffsets.data(), nullptr, scratch->data());
        for (std::uint32_t i = 0u; i < entry->numTargets; ++i) {
            unit->targets[entry->targetsFirst + i].offset = targetOffsets[i];
        }
        return;
    }
    ConstraintsTransform result = identityTransform();
    constraints::neutral(*unit, group, e, nullptr, &result, scratch->data());
    const ConstraintsTransform& neutral = entry->neutral;
    store(constraints::broadcast<float>(neutral.translation) - constraints::broadcast<float>(result.translation),
          &entry->offset.translation);
    store(tdm::conjugate(constraints::broadcast<float>(result.rotation)) * constraints::broadcast<float>(neutral.rotation),
          &entry->offset.rotation);
}

N2IO_IGNORE_USELESS_CAST_PUSH

// The unit's groups over `order`, the entries' evaluation order; `groupOf` each entry's group. `earliest[p]` leads,
// through places a dependency or a slot both write links the entry at place p to, to the earliest place of p's group:
// the groups are the dependencies' and the shared slots' connected entries, whatever order the links are made in.
void formGroups(const ConstraintsDependencies& dependencies,
                ConstArrayView<EntryBuild> builds,
                ConstArrayView<std::uint32_t> order,
                TablesBuild* tables,
                Vector<std::uint32_t>* groupOf,
                MemoryResource* memRes) {
    const auto numEntries = static_cast<std::uint32_t>(order.size());
    Vector<std::uint32_t> placeOfEntry{numEntries, 0u, memRes};
    Vector<std::uint32_t> earliest{numEntries, 0u, memRes};
    for (std::uint32_t p = 0u; p < numEntries; ++p) {
        placeOfEntry[order[p]] = p;
        earliest[p] = p;
    }
    // The walk's end; every place passed on the way points at it afterwards.
    const auto firstPlace = [&earliest](std::uint32_t p) {
        std::uint32_t first = p;
        while (earliest[first] != first) {
            first = earliest[first];
        }
        while (earliest[p] != first) {
            const std::uint32_t next = earliest[p];
            earliest[p] = first;
            p = next;
        }
        return first;
    };
    const auto linkEntries = [&placeOfEntry, &earliest, &firstPlace](std::uint32_t a, std::uint32_t b) {
        const std::uint32_t one = firstPlace(placeOfEntry[a]);
        const std::uint32_t other = firstPlace(placeOfEntry[b]);
        earliest[std::max(one, other)] = std::min(one, other);
    };
    const ConstArrayView<ConstraintsEntry> entries{tables->entries};
    for (std::uint32_t w = 0u; w < numEntries; ++w) {
        forEachReaderOf(dependencies, builds, entries, w, [&linkEntries, w](std::uint32_t r) { linkEntries(w, r); });
    }
    for (std::size_t j = 0ul; j + 1ul < dependencies.writerOffsets.size(); ++j) {
        for (std::uint32_t i = dependencies.writerOffsets[j]; i < dependencies.writerOffsets[j + 1ul]; ++i) {
            for (std::uint32_t k = i + 1u; k < dependencies.writerOffsets[j + 1ul]; ++k) {
                const std::uint32_t a = dependencies.writers[i];
                const std::uint32_t b = dependencies.writers[k];
                for (std::size_t c = 0ul; c < kWidestTransformStride; ++c) {
                    if ((entries[a].writes[c] != kInvalidSlot) && (entries[b].writes[c] != kInvalidSlot)) {
                        linkEntries(a, b);
                        break;
                    }
                }
            }
        }
    }
    // The groups numbered by their earliest places, each one's entries counted, then laid out back to back by place.
    Vector<std::uint32_t> groupAt{numEntries, 0u, memRes};
    Vector<ConstraintsGroup> groups{memRes};
    for (std::uint32_t p = 0u; p < numEntries; ++p) {
        const std::uint32_t first = firstPlace(p);
        if (first == p) {
            groupAt[p] = static_cast<std::uint32_t>(groups.size());
            groups.push_back(ConstraintsGroup{});
        } else {
            groupAt[p] = groupAt[first];
        }
        ++groups[groupAt[p]].numEntries;
    }
    std::uint32_t laid = 0u;
    for (ConstraintsGroup& group : groups) {
        group.entriesFirst = laid;
        laid += group.numEntries;
        group.numEntries = 0u;
    }
    tables->groupEntries.resize(numEntries);
    for (std::uint32_t p = 0u; p < numEntries; ++p) {
        ConstraintsGroup& group = groups[groupAt[p]];
        tables->groupEntries[group.entriesFirst + group.numEntries++] = order[p];
    }
    // Per unit joint the group that listed it last and the group whose entry wrote it last.
    Vector<std::uint32_t> listedBy{tables->joints.size(), kNoConstraintGroup, memRes};
    Vector<std::uint32_t> writtenBy{tables->joints.size(), kNoConstraintGroup, memRes};
    tables->groups.reserve(groups.size());
    for (ConstraintsGroup group : groups) {
        const auto p = static_cast<std::uint32_t>(tables->groups.size());
        const std::uint32_t* groupEntries = tables->groupEntries.data() + group.entriesFirst;
        group.jointsFirst = static_cast<std::uint32_t>(tables->groupJoints.size());
        for (std::uint32_t i = 0u; i < group.numEntries; ++i) {
            const std::uint32_t constrained = tables->entries[groupEntries[i]].constrained;
            if (constrained != kNoConstraintJoint) {
                writtenBy[constrained] = p;
            }
        }
        // The joints of a path the group has yet to list.
        const auto list = [&](std::uint32_t first, std::uint32_t numSteps) {
            for (std::uint32_t k = 0u; k < numSteps; ++k) {
                const std::uint32_t joint = tables->steps[first + k].joint;
                if (listedBy[joint] == p) {
                    continue;
                }
                tables->groupJoints.push_back(ConstraintsGroupJoint{joint, (writtenBy[joint] == p) ? p : listedBy[joint]});
                listedBy[joint] = p;
            }
        };
        for (std::uint32_t i = 0u; i < group.numEntries; ++i) {
            const ConstraintsEntry& entry = tables->entries[groupEntries[i]];
            for (std::uint32_t t = 0u; t < entry.numTargets; ++t) {
                const ConstraintsTarget& target = tables->targets[entry.targetsFirst + t];
                list(target.pathFirst, target.numPathSteps);
            }
            list(entry.upPathFirst, entry.numUpPathSteps);
        }
        group.numJoints = static_cast<std::uint32_t>(tables->groupJoints.size()) - group.jointsFirst;
        for (std::uint32_t i = 0u; i < group.numEntries; ++i) {
            (*groupOf)[groupEntries[i]] = p;
        }
        tables->groups.push_back(group);
    }
}

N2IO_IGNORE_USELESS_CAST_POP

// The chunks of `unit`, the compile's and the restore's alike: the Prepare chunk over `lods`, then group r's chunk
// 1 + r, Overwrite, of groupSize(r), its ports declared by `groupPorts->declare(1 + r, r)` ahead of its settings.
template<typename TGroupPorts>
Result declareChunks(Ports* ports, const ConstraintsComputeUnit& unit, dna3::LODRange lods, TGroupPorts* groupPorts) {
    ChunkConfig chunkConfig{lods};
    chunkConfig.type = ChunkType::Prepare;
    Result declared = ports->configure(0u, chunkConfig);
    chunkConfig.type = ChunkType::Compute;
    chunkConfig.store = StorePolicy::Overwrite;
    for (std::uint32_t r = 0u; declared && (r < unit.groups.size()); ++r) {
        declared = groupPorts->declare(1u + r, r);
        if (declared) {
            chunkConfig.size = unit.groupSize(r);
            declared = ports->configure(1u + r, chunkConfig);
        }
    }
    return declared;
}

// A group's ports in a compile, by object: its joints' whole spans, its aims' own translations and its weight controls
// read, its entries' writes written; the slots they resolve to land in the unit.
struct ObjectPorts {
    Ports* ports;
    const TransformLayout* layout;
    ConstArrayView<EntryBuild> builds;
    ConstArrayView<PersistentId> weightControls;
    ConstArrayView<PersistentId> hierarchyIdOfUnitJoint;
    ConstraintsComputeUnit* unit;
    Vector<PersistentId> joints;
    Vector<JointAttribute> attributes;
    PortObjects controls;

    Result declare(std::uint32_t k, std::uint32_t r) {
        ConstraintsComputeUnit& target = *unit;
        const ConstraintsGroup& group = target.groups[r];
        const std::uint32_t* groupEntries = target.groupEntries.data() + group.entriesFirst;
        const ConstraintsGroupJoint* groupJoints = target.groupJoints.data() + group.jointsFirst;
        const Slot stride = layout->stride;
        joints.clear();
        attributes.clear();
        controls.clear();
        for (std::uint32_t j = 0u; j < group.numJoints; ++j) {
            for (Slot c = 0u; c < stride; ++c) {
                joints.push_back(hierarchyIdOfUnitJoint[groupJoints[j].joint]);
                attributes.push_back(layout->attributes[c]);
            }
        }
        for (std::uint32_t i = 0u; i < group.numEntries; ++i) {
            const ConstraintsEntry& entry = target.entries[groupEntries[i]];
            if (entry.type == ConstraintKind::Aim) {
                for (Slot c = 0u; c < 3u; ++c) {
                    joints.push_back(builds[groupEntries[i]].constrained);
                    attributes.push_back(attributeAt(JointAttribute::TranslationX, static_cast<std::uint8_t>(c)));
                }
            }
            for (std::uint32_t t = 0u; t < entry.numTargets; ++t) {
                const PersistentId control = weightControls[entry.targetsFirst + t];
                if (control != PersistentId{}) {
                    controls.add(control);
                }
            }
        }
        Result declared = ports->read(k,
                                      AddressSpace::Transform,
                                      ConstArrayView<PersistentId>{joints},
                                      ConstArrayView<JointAttribute>{attributes});
        if (declared) {
            declared = ports->read(k, AddressSpace::Control, ConstArrayView<PersistentId>{controls.objects});
        }
        joints.clear();
        attributes.clear();
        for (std::uint32_t i = 0u; i < group.numEntries; ++i) {
            const ConstraintsEntry& entry = target.entries[groupEntries[i]];
            for (Slot c = 0u; c < stride; ++c) {
                if (entry.writes[c] != kInvalidSlot) {
                    joints.push_back(builds[groupEntries[i]].constrained);
                    attributes.push_back(layout->attributes[c]);
                }
            }
        }
        if (declared) {
            declared = ports->write(k,
                                    AddressSpace::Transform,
                                    ConstArrayView<PersistentId>{joints},
                                    ConstArrayView<JointAttribute>{attributes});
        }
        if (declared) {
            land(k, group);
        }
        return declared;
    }

    void land(std::uint32_t k, const ConstraintsGroup& group) {
        ConstraintsComputeUnit& target = *unit;
        const std::uint32_t* groupEntries = target.groupEntries.data() + group.entriesFirst;
        const ConstraintsGroupJoint* groupJoints = target.groupJoints.data() + group.jointsFirst;
        const Slot stride = layout->stride;
        const auto transformSlots = ports->readSlots(k, AddressSpace::Transform);
        const auto controlSlots = ports->readSlots(k, AddressSpace::Control);
        const auto writeSlots = ports->writeSlots(k, AddressSpace::Transform);
        std::size_t transform = 0ul;
        for (std::uint32_t j = 0u; j < group.numJoints; ++j) {
            target.joints[groupJoints[j].joint].first = transformSlots[transform];
            transform += stride;
        }
        std::size_t position = 0ul;
        std::size_t written = 0ul;
        for (std::uint32_t i = 0u; i < group.numEntries; ++i) {
            ConstraintsEntry& entry = target.entries[groupEntries[i]];
            if (entry.type == ConstraintKind::Aim) {
                for (Slot c = 0u; c < 3u; ++c) {
                    entry.constrainedTranslation[c] = transformSlots[transform++];
                }
            }
            for (std::uint32_t t = 0u; t < entry.numTargets; ++t) {
                if (weightControls[entry.targetsFirst + t] != PersistentId{}) {
                    target.targets[entry.targetsFirst + t].weightControl = controlSlots[controls.positions[position++]];
                }
            }
            for (Slot c = 0u; c < stride; ++c) {
                if (entry.writes[c] != kInvalidSlot) {
                    entry.writes[c] = writeSlots[written++];
                }
            }
        }
    }
};

// A group's ports in a restore, by slot, in the order ObjectPorts declares them: each joint's span from its first slot,
// each aim's translation, each weight control once in first-use order, each write.
struct SlotPorts {
    Ports* ports;
    const ConstraintsComputeUnit* unit;
    Vector<Slot> transforms;
    Vector<Slot> controls;
    Vector<Slot> writes;

    Result declare(std::uint32_t k, std::uint32_t r) {
        const ConstraintsComputeUnit& target = *unit;
        const ConstraintsGroup& group = target.groups[r];
        const std::uint32_t* groupEntries = target.groupEntries.data() + group.entriesFirst;
        const ConstraintsGroupJoint* groupJoints = target.groupJoints.data() + group.jointsFirst;
        const Slot stride = target.layout.stride;
        transforms.clear();
        controls.clear();
        writes.clear();
        for (std::uint32_t j = 0u; j < group.numJoints; ++j) {
            const Slot first = target.joints[groupJoints[j].joint].first;
            for (Slot c = 0u; c < stride; ++c) {
                transforms.push_back(static_cast<Slot>(first + c));
            }
        }
        for (std::uint32_t i = 0u; i < group.numEntries; ++i) {
            const ConstraintsEntry& entry = target.entries[groupEntries[i]];
            if (entry.type == ConstraintKind::Aim) {
                transforms.insert(transforms.end(), entry.constrainedTranslation, entry.constrainedTranslation + 3);
            }
            for (std::uint32_t t = 0u; t < entry.numTargets; ++t) {
                const Slot control = target.targets[entry.targetsFirst + t].weightControl;
                if ((control != kInvalidSlot) && (std::find(controls.begin(), controls.end(), control) == controls.end())) {
                    controls.push_back(control);
                }
            }
            for (Slot c = 0u; c < stride; ++c) {
                if (entry.writes[c] != kInvalidSlot) {
                    writes.push_back(entry.writes[c]);
                }
            }
        }
        Result declared = ports->read(k, AddressSpace::Transform, ConstArrayView<Slot>{transforms});
        if (declared) {
            declared = ports->read(k, AddressSpace::Control, ConstArrayView<Slot>{controls});
        }
        if (declared) {
            declared = ports->write(k, AddressSpace::Transform, ConstArrayView<Slot>{writes});
        }
        return declared;
    }
};

}  // namespace

ConstraintsComputeModule::ConstraintsComputeModule(const Configuration& config_) :
    config{config_},
    transformLayout{config_},
    features{featuresOf(config_.cpu)} {
}

ComputeUnit* ConstraintsComputeModule::createUnit(MemoryResource* memRes) const {
    return PolyAllocator<ConstraintsComputeUnit>{memRes}.newObject(memRes);
}

void ConstraintsComputeModule::destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<ConstraintsComputeUnit>{memRes}.deleteObject(static_cast<ConstraintsComputeUnit*>(unit));
}

ComputeState* ConstraintsComputeModule::createState(const ComputeUnit* unit,
                                                    Lane numLanes,
                                                    std::uint32_t /*unused*/,
                                                    MemoryResource* memRes) const {
    return createLaneListsState<ConstraintsComputeState>(numLanes,
                                                         kListEveryLane,
                                                         memRes,
                                                         *static_cast<const ConstraintsComputeUnit*>(unit),
                                                         numLanes,
                                                         memRes);
}

void ConstraintsComputeModule::destroyState(ComputeState* state, MemoryResource* memRes) const {
    PolyAllocator<ConstraintsComputeState>{memRes}.deleteObject(static_cast<ConstraintsComputeState*>(state));
}

// The constraints tables, then the jointIdTable whose joints an id keeps for the finer ones.
constexpr UnitType kConstraintsUnitTypes[] = {dna3::units::transformConstraintIdTable,
                                              dna3::units::directionConstraintIdTable,
                                              dna3::units::jointIdTable};
constexpr std::size_t kNumConstraintsTables = 2ul;

ModuleMetadata ConstraintsComputeModule::metadata() const {
    return ModuleMetadata{ConstArrayView<UnitType>{kConstraintsUnitTypes, 3ul},
                          units::compiledConstraints,
                          1u,
                          0u,
                          ConstArrayView<UnitType>{},
                          UnitType{}};
}

N2IO_IGNORE_USELESS_CAST_PUSH

Result ConstraintsComputeModule::compile(CompileContext* context, ComputeUnit* computeUnit) const {
    const Fragment& fragment = context->fragment();
    Ports* ports = context->ports();
    const n2io::UnitId unitId = context->metadata().unitId;
    const ModuleUnits& published = CompileContextAccess::published(*context);
    auto& unit = *static_cast<ConstraintsComputeUnit*>(computeUnit);
    MemoryResource* memRes = unit.memRes;
    unit.unit = unitId;
    unit.layout = transformLayout;
    // The id keeps its joints where a finer id lists a constraints table, waiting while its jointIdTable unit is not
    // loaded; past that, an id listing no constraints table compiles nothing. Kept only where the reservation holds
    // the table's slot base: a table that arrived after it is one it did not reserve, UnknownObject as for a port.
    const n2io::Unit jointTable = fragment.unit(dna3::units::jointIdTable, unitId);
    const ResidentUnits& resident = CompileContextAccess::units(*context);
    std::uint32_t kept = 0u;
    if (jointTable && resident.listedFiner(ConstArrayView<UnitType>{kConstraintsUnitTypes, kNumConstraintsTables}, unitId)) {
        if (jointTable.status() != n2io::UnitStatus::Ready) {
            return Status::NotResident;
        }
        const n2io::LengthType joints = fragment.joints(unitId).ids().length();
        if (joints != 0u) {
            if (ports->slotBaseOf(AddressSpace::Transform, dna3::objects::Joint, unitId) == kInvalidSlot) {
                return Status::UnknownObject;
            }
            // A finer compile finds no joint past the ones kept, and reads it as no coarser unit kept it.
            kept = static_cast<std::uint32_t>(std::min(joints, n2io::LengthType{std::numeric_limits<std::uint32_t>::max()}));
        }
    }
    TablesBuild tables{memRes};
    if (!fragment.unit(dna3::units::transformConstraintIdTable, unitId) &&
        !fragment.unit(dna3::units::directionConstraintIdTable, unitId)) {
        const Result laid = layTables(fragment, kept, tables, &unit);
        return laid ? makeView(&unit) : laid;
    }
    ConstraintsSource source{memRes};
    const Result read = source.read(fragment, resident, unitId);
    if (!read) {
        return read;
    }
    if (source.entries.empty()) {
        const Result laid = layTables(fragment, kept, tables, &unit);
        return laid ? makeView(&unit) : laid;
    }
    const Result convention = conventionOf(fragment, config.rotationType, &unit.convention);
    if (!convention) {
        return convention;
    }

    Hierarchy hierarchy{fragment, resident, ports, published, unitId, unit.convention, angleScaleOf(unit.convention), memRes};
    EntriesWalk walk{&fragment,
                     &source,
                     &transformLayout,
                     &hierarchy,
                     Vector<std::uint32_t>{memRes},
                     Vector<std::uint32_t>{memRes}};
    EntriesBuild built{memRes};
    // The steps counted ahead of any table growing: past a Lengths field's 32 bits the unit is refused with nothing
    // built, else the steps are laid at their length.
    std::uint64_t numSteps = 0u;
    const Result counted = countSteps(&walk, &numSteps);
    if (!counted) {
        return counted;
    }
    if (numSteps > std::numeric_limits<std::uint32_t>::max()) {
        return Status::ModuleRefused;
    }
    const auto numEntries = static_cast<std::uint32_t>(source.entries.size());
    tables.entries.reserve(numEntries);
    tables.targets.reserve(source.targets.size());
    tables.steps.reserve(static_cast<std::size_t>(numSteps));
    built.builds.reserve(numEntries);
    built.weightControls.reserve(source.targets.size());
    built.offsetSources.reserve(numEntries);
    const Result formed = formEntries(&walk, &tables, &built);
    if (!formed) {
        return formed;
    }
    const ConstArrayView<EntryBuild> builds{built.builds};
    Vector<std::uint32_t> groupOf{numEntries, 0u, memRes};
    // The dependencies and the order end with the groups, ahead of the block.
    {
        // Write-before-read by hierarchy joint, read before the steps are numbered onto the unit's joints.
        const ConstraintsDependencies dependencies =
            dependenciesOf(builds, ConstArrayView<ConstraintsPathStep>{tables.steps}, hierarchy.ids.size(), memRes);

        // The unit's joints: the hierarchy joints a path reads, in first-use order; the steps numbered onto them and
        // the constrained joints a path reads marked for the kernel to build behind their writes.
        for (ConstraintsPathStep& step : tables.steps) {
            std::uint32_t& index = hierarchy.unitIndex[step.joint];
            if (index == kNoConstraintJoint) {
                index = static_cast<std::uint32_t>(tables.joints.size());
                ConstraintsJoint joint{};
                joint.first = kInvalidSlot;
                joint.neutral = hierarchy.neutrals[step.joint];
                tables.joints.push_back(joint);
            }
            step.joint = index;
        }
        for (std::uint32_t e = 0u; e < numEntries; ++e) {
            tables.entries[e].constrained = hierarchy.unitIndex[builds[e].constrainedJoint];
        }
        Vector<std::uint32_t> order{memRes};
        if (!orderEntries(dependencies, builds, ConstArrayView<ConstraintsEntry>{tables.entries}, &order, memRes)) {
            return Status::PortCycle;
        }
        formGroups(dependencies, builds, ConstArrayView<std::uint32_t>{order}, &tables, &groupOf, memRes);
    }
    // The offsets and the slots below are written through the views, the block holding every table from here.
    const Result laid = layTables(fragment, kept, tables, &unit);
    tables.release();
    const Result viewed = laid ? makeView(&unit) : laid;
    if (!viewed) {
        return viewed;
    }
    AlignedVector<float> scratch{memRes};
    for (std::uint32_t e = 0u; e < numEntries; ++e) {
        deriveOffsets(e, groupOf[e], built.offsetSources[e], &unit, &scratch, memRes);
    }
    // The Prepare chunk and a chunk per group, each at every LOD the unit's chunk states, its entries being active at
    // each of them. A group's chunk declares its reads (its joints' whole spans, its aims' own translations, its weight
    // controls) and its entries' writes, and lands the slots in the unit.
    unit.numLODs = context->metadata().numLODs;
    Vector<PersistentId> hierarchyIdOfUnitJoint{unit.joints.size(), PersistentId{}, memRes};
    for (std::size_t h = 0ul; h < hierarchy.unitIndex.size(); ++h) {
        if (hierarchy.unitIndex[h] != kNoConstraintJoint) {
            hierarchyIdOfUnitJoint[hierarchy.unitIndex[h]] = hierarchy.ids[h];
        }
    }
    ObjectPorts objectPorts{ports,
                            &transformLayout,
                            builds,
                            ConstArrayView<PersistentId>{built.weightControls},
                            ConstArrayView<PersistentId>{hierarchyIdOfUnitJoint},
                            &unit,
                            Vector<PersistentId>{memRes},
                            Vector<JointAttribute>{memRes},
                            PortObjects{memRes}};
    return declareChunks(ports, unit, context->metadata().lods, &objectPorts);
}

N2IO_IGNORE_USELESS_CAST_POP

Result ConstraintsComputeModule::dump(const ComputeUnit* computeUnit,
                                      const Ports& ports,
                                      Fragment* fragment,
                                      n2io::UnitKey key) const {
    if (fragment == nullptr) {
        return Status::NullArgument;
    }
    const auto& unit = *static_cast<const ConstraintsComputeUnit*>(computeUnit);
    // The chunks are the ones restore declares again from the unit and the span its chunk states: none without a group.
    const dna3::LODRange lods = spanOf(setAt(lodSetsOf(*fragment), key.id));
    const std::uint32_t numChunks = (unit.groups.size() == 0u) ? 0u : unit.numChunks();
    bool dumped = (ports.chunks() == numChunks);
    for (std::uint32_t k = 0u; dumped && (k < numChunks); ++k) {
        const dna3::LODRange declared = ports.configuration(k).lods;
        dumped = (declared.first == lods.first) && (declared.last == lods.last);
    }
    dumped = dumped && (impl::dumpCompiledTables<format::CompiledConstraintsUnit>(dna3::ext::image(fragment),
                                                                                  key.id,
                                                                                  unit,
                                                                                  ports,
                                                                                  {},
                                                                                  FloatingPointType::Float,
                                                                                  unit.memRes) != nullptr);
    return dumped ? Result{Status::Ok} : Result{Status::ModuleRefused, dna3::units::transformConstraintIdTable};
}

// The members a compile sets outside the block are formed again as it forms them: the id, the layout, and where an
// entry stands the convention and the number of LODs.
Result ConstraintsComputeModule::restore(CompileContext* context, ComputeUnit* computeUnit) const {
    auto& unit = *static_cast<ConstraintsComputeUnit*>(computeUnit);
    const n2io::UnitId unitId = context->metadata().unitId;
    const Result refused{Status::ModuleRefused, dna3::units::transformConstraintIdTable};
    using Unit = format::CompiledConstraintsUnit;
    impl::CompiledArrays arrays;
    if (!impl::readCompiledArrays<Unit>(impl::compiledUnitBytes<Unit>(context->fragment(), unitId), &arrays)) {
        return refused;
    }
    // The image's bytes may move after they are read: the bounds walk reads the copies alone.
    using Fields = n2io::Reflect<Unit>;
    const ConstraintsCompiledTables::Lengths lengths{arrays.lengthOf<Unit, Fields::Hierarchy>(),
                                                     arrays.lengthOf<Unit, Fields::Entries>(),
                                                     arrays.lengthOf<Unit, Fields::Targets>(),
                                                     arrays.lengthOf<Unit, Fields::Joints>(),
                                                     arrays.lengthOf<Unit, Fields::Groups>(),
                                                     arrays.lengthOf<Unit, Fields::GroupJoints>(),
                                                     arrays.lengthOf<Unit, Fields::Steps>(),
                                                     arrays.lengthOf<Unit, Fields::GroupEntries>()};
    const Result restored =
        impl::restoreCompiledTables(arrays, lengths, context->ports(), &unit, {}, FloatingPointType::Float, unit.memRes);
    if (!restored) {
        return (restored.status == Status::NotResident) ? restored : refused;
    }
    unit.unit = unitId;
    unit.layout = transformLayout;
    // A finer compile reads a kept joint by its slot in the jointIdTable at the unit's id: no more joints than the
    // reservation holds slots of that table for, a compile keeping as many as the table holds. The path joints, which
    // size the pool buffer, no more than the reservation's Transform ceiling holds spans for: a compile lists each
    // joint once, its span of its own below that ceiling.
    const Fragment& fragment = context->fragment();
    const CompileFrame* reserved = PortsAccess::frame(*context->ports());
    const SlotBase* based = (reserved == nullptr) ? nullptr
                                                  : reservedTable(*reserved->bases,
                                                                  FragmentKey{fragment.assetId(), fragment.fragmentId()},
                                                                  unitId,
                                                                  dna3::objects::Joint,
                                                                  AddressSpace::Transform);
    const std::uint64_t basedLength = (based == nullptr) ? 0u : based->length;
    const std::uint64_t transformCeiling = (reserved == nullptr) ? 0u : reserved->ceilings[spaceIndex(AddressSpace::Transform)];
    if ((std::uint64_t{unit.hierarchy.size()} * transformLayout.stride > basedLength) ||
        (std::uint64_t{unit.joints.size()} * transformLayout.stride > transformCeiling) ||
        ((unit.entries.size() == 0u) != (unit.groups.size() == 0u)) || !unit.bounded()) {
        return refused;
    }
    if (unit.entries.size() == 0u) {
        return makeView(&unit);
    }
    if (!conventionOf(context->fragment(), config.rotationType, &unit.convention)) {
        return refused;
    }
    unit.numLODs = context->metadata().numLODs;
    SlotPorts slotPorts{context->ports(), &unit, Vector<Slot>{unit.memRes}, Vector<Slot>{unit.memRes}, Vector<Slot>{unit.memRes}};
    const Result declared = declareChunks(context->ports(), unit, context->metadata().lods, &slotPorts);
    return declared ? makeView(&unit) : declared;
}

Result ConstraintsComputeModule::makeView(ConstraintsComputeUnit* unit) const {
    const Result viewed = unit->view();
    unit->kernels = &constraintsKernels(features);
    unit->angleScale = angleScaleOf(unit->convention);
    unit->unitScale = unit->convention.degrees ? static_cast<float>(180.0 / tdm::pi()) : 1.0f;
    std::uint64_t weightSpan = 0u;
    for (const ConstraintsEntry& entry : unit->entries) {
        if (entry.type == ConstraintKind::Transform) {
            weightSpan = std::max(weightSpan, std::uint64_t{entry.numTargets});
        }
    }
    unit->scratchLength =
        (std::uint64_t{unit->joints.size()} * constraints::kLocalFloats + weightSpan) * unit->kernels->laneWidth;
    return viewed;
}

void ConstraintsComputeModule::evaluate(const ComputeUnit* unit,
                                        ComputePoolState* pool,
                                        ComputeState* state,
                                        const Chunk& chunk) const {
    RigInstance* instance = pool->instance();
    const auto& target = *static_cast<const ConstraintsComputeUnit*>(unit);
    const std::uint32_t numChunks = target.numChunks();
    if ((chunk.begin >= numChunks) || (chunk.end <= chunk.begin)) {
        return;
    }
    ChunkLaneLists* laneLists = laneListsOf(state);
    const std::uint32_t begin = chunk.begin;
    const std::uint32_t end = std::min(chunk.end, numChunks);
    if (begin == 0u) {
        partitionLanes(instance, chunk.lod, pool->lod(0u), &kListEveryLane, laneLists);
    }
    const LaneLists& lists = listsAt(laneLists, chunk.lod, pool->lod(0u));
    const std::uint32_t groupBegin = std::max(begin, 1u) - 1u;
    if (groupBegin + 1u >= end) {
        return;
    }
    target.kernels->solve(target,
                          groupBegin,
                          end - 1u,
                          instance->values(AddressSpace::Transform).data(),
                          static_cast<const RigInstance*>(instance)->values(AddressSpace::Control).data(),
                          instance->laneStride(),
                          lists.laneList,
                          lists.listed,
                          pool->buffer());
}

}  // namespace rl5
