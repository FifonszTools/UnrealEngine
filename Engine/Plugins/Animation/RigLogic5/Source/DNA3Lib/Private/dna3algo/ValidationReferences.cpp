// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationContext.h"

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"

#include <dna3/Fragment.h>
#include <dna3/Introspect.h>
#include <dna3/Types.h>
#include <dna3/views/DeltaBlockProxy.h>
#include <dna3/views/DeltaBlocks.h>
#include <dna3/views/DirectionConstraints.h>
#include <dna3/views/MLOperations.h>
#include <dna3/views/RBFPoses.h>
#include <dna3/views/Swings.h>
#include <dna3/views/TransformConstraints.h>
#include <dna3/views/Twists.h>

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/Introspect.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

// `ref` is of another kind than the Target its column declares.
bool wrongKind(PersistentId ref, const n2io::ReferenceMetadata& metadata) {
    return metadata.targetObjectType != n2io::kNoTargetObjectType && ref.objectType() != metadata.targetObjectType;
}

// The referrer of the cells read last: the LODs `object` is active at where the
// census places it (`owned`), else those of the unit's `placement`; read
// again where the object or the unit changes.
struct CachedReferrer {
    PersistentId object;
    bool read;
    bool owned;
    dna3::LODSet referrer;
};

// One reference cell of `object`'s entry. `admitted` is the scope's verdict
// on the cell: a refused one is read for its target's need alone.
void checkRef(const Context& ctx,
              Reporter& reporter,
              PersistentId ref,
              const n2io::ReferenceMetadata& metadata,
              PersistentId object,
              const dna3::LODSet& placement,
              CachedReferrer* cached,
              bool closureBound,
              bool admitted) {
    if (!reporter.keepWalking()) {
        return;
    }
    const n2io::UnitId unitId = metadata.unitId;
    if (admitted && ctx.defined.count(ref) == 0u) {
        if (!ctx.config.selects(IssueType::References)) {
            return;
        }
        if (!holdsWholeAsset(ctx)) {
            return;
        }
        const dna3::PathSubscripts at = dna3::subscriptsOf(metadata.path);
        Issue issue = makeIssue(IssueCode::DanglingReference, unitId, metadata.field);
        issue.object = object;
        issue.reference = ref;
        issue.index = at.index;
        issue.subIndex = at.subIndex;
        reporter.report(issue);
        return;
    }
    if (!closureBound || !ctx.closureChecked || !ctx.setsChecked) {
        return;
    }
    const ActivityMap& activity = ctx.activity();
    const auto target = activity.find(ref);
    if (target == activity.end() || impl::everyLOD(target->second.set)) {
        return;
    }
    if (!cached->read || cached->object != object) {
        dna3::LODSet self = placement;
        bool owned = false;
        if (!isNull(object)) {
            const auto found = activity.find(object);
            if (found != activity.end() && !impl::everyLOD(found->second.set)) {
                self = found->second.set;
                owned = true;
            }
        }
        *cached = CachedReferrer{object, true, owned, self};
    }
    const dna3::LODSet& self = cached->referrer;
    n2io::UnitId highest = 0u;
    if (impl::everyLOD(self) || !highestLODOf(self, &highest)) {
        return;
    }
    if (ctx.needsWhole && object != ref && (!target->second.needed || highest > target->second.need)) {
        target->second.need = highest;
        target->second.needed = true;
    }
    if (!admitted) {
        return;
    }
    n2io::UnitId violating = 0u;
    if (impl::lowestLODOutside(self, target->second.set, &violating)) {
        const dna3::PathSubscripts at = dna3::subscriptsOf(metadata.path);
        Issue issue = makeIssue(IssueCode::InactiveReferenceAtLOD, unitId, metadata.field);
        issue.lod = violating;
        issue.object = object;
        issue.reference = ref;
        issue.index = at.index;
        issue.subIndex = at.subIndex;
        reporter.report(issue);
    }
}

bool mlConfigurationUnit(n2io::UnitType type) {
    return type == dna3::units::mlNetwork || type == dna3::units::mlGather || type == dna3::units::mlWeightedSum ||
           type == dna3::units::mlControlScatter || type == dna3::units::mlTransformScatter;
}

// Which unit types of the schema key their entries, which declare a
// reference cell that is not itself an OwnerRef - the cells an owner
// attributes to the object it names - which declare an OwnerRef cell (the
// ML configuration units aside), whether the owner of a keyless unit's
// entries is an object of a Partitioned table, and the field of a keyless
// record's own scalar OwnerRef (its records' owner source; nullptr without
// one).
// Read once per process: the schema is static. Past the bound every unit
// counts as keyed and anchored (the walk then opens it).
struct ReferenceBearing {
    static constexpr std::size_t kMaxUnits = 128u;

    struct Entry {
        n2io::UnitType unit;
        bool keyed;
        bool anchoredCells;
        bool ownerCells;
        bool ownerOnAxis;
        const char* recordOwner;

        // A keyless Partitioned unit holds each entry in
        // its owner's unit - a chunk stating no LOD holds entries as any unit
        // does - when that owner is on the axis: a delta block is its
        // rig-global group's, so its rows are placed by their unit. A keyed
        // slot's OwnerRef cell is its entry's, placed by the key.
        bool placesEntries() const {
            return !keyed && ownerCells && ownerOnAxis && impl::placedOnAxis(unit);
        }

        // An entry's OwnerRef cell names the owner of the unit it sits in -
        // referrer and target coincide - where the unit places its entries,
        // and in an ML configuration unit, whose rows
        // MLOperationConfigurationOwnerInvalid holds to their operation's
        // chunk.
        bool ownerCoincides() const {
            return placesEntries() || mlConfigurationUnit(unit);
        }

        // A keyless unit's own entry names its owner, a null cell being
        // RequiredReferenceNull's: the ML configuration units and the part
        // units check theirs under their own codes.
        bool ownerRequired() const {
            return !keyed && ownerCells && unit != dna3::units::partMembers && unit != dna3::units::partMemberRoles;
        }

        // Whether an entry of the unit carries a cell checked for the object
        // the entry is attributed to.
        bool ownedCells() const {
            return anchoredCells || placesEntries();
        }
    };

    Entry entries[kMaxUnits];
    std::size_t numEntries;
    bool overflow;

    Entry of(n2io::UnitType unit) const {
        for (std::size_t i = 0; i < numEntries; ++i) {
            if (entries[i].unit == unit) {
                return entries[i];
            }
        }
        return Entry{unit, overflow, overflow, false, false, nullptr};
    }
};

struct ReferenceBearingCollector : n2io::SchemaVisitor {
    ReferenceBearing bearing;
    std::size_t current;

    ReferenceBearingCollector() :
        bearing{},
        current{ReferenceBearing::kMaxUnits} {
    }

    void onUnitBegin(const n2io::UnitMetadata& metadata) override {
        for (current = 0; current < bearing.numEntries; ++current) {
            if (bearing.entries[current].unit == metadata.type) {
                return;
            }
        }
        if (bearing.numEntries == ReferenceBearing::kMaxUnits) {
            bearing.overflow = true;
            current = ReferenceBearing::kMaxUnits;
            return;
        }
        bearing.entries[bearing.numEntries] = ReferenceBearing::Entry{metadata.type, false, false, false, false, nullptr};
        current = bearing.numEntries;
        ++bearing.numEntries;
    }

    void onTableBegin(const char* /*unitLabel*/, n2io::ObjectType /*assigns*/) override {
        if (current < bearing.numEntries) {
            bearing.entries[current].keyed = true;
        }
    }

    void onFieldBegin(const n2io::FieldMetadata& metadata) override {
        if (current >= bearing.numEntries || metadata.semantic != n2io::FieldSemantic::Reference) {
            return;
        }
        if (!n2io::anyOf(metadata.flags, n2io::RefFlags::OwnerRef)) {
            bearing.entries[current].anchoredCells = true;
            return;
        }
        ReferenceBearing::Entry& entry = bearing.entries[current];
        entry.ownerCells = !mlConfigurationUnit(entry.unit);
        // The entries' owner is the one a record's scalar OwnerRef names, or
        // without one the unit's OwnerRef anchor column; a cell without a
        // declared Target may name an object on the axis.
        const bool recordOwner = metadata.ownershipScope == n2io::OwnershipScope::Record;
        if (entry.recordOwner != nullptr) {
            return;
        }
        entry.ownerOnAxis =
            metadata.targetObjectType == n2io::kNoTargetObjectType || impl::assignedOnAxis(metadata.targetObjectType);
        if (recordOwner) {
            entry.recordOwner = metadata.field;
        }
    }
};

const ReferenceBearing& referenceBearing() {
    static const ReferenceBearing bearing = [] {
        ReferenceBearingCollector collector;
        N2IO_UNUSED(dna3::introspect(&collector));
        return collector.bearing;
    }();
    return bearing;
}

// Whether one unit holds an entry an enumerating scope owns: a keyed entry
// of the set, or - in a keyless unit whose entries carry owned cells - an
// entry an anchor-group column attributes to one of the set.
struct UnitSelector : n2io::TableVisitor {
    const OwnerSet* owners;
    ReferenceBearing::Entry bearing;
    bool hit = false;

    bool onKeyTable(const n2io::KeyTableMetadata& /*metadata*/,
                    n2io::Buffer<const PersistentId> ids,
                    n2io::Buffer<n2io::Buffer<const char>> /*names*/,
                    n2io::KeyColumns /*references*/) override {
        for (std::size_t i = 0; i < owners->numIds && !hit; ++i) {
            hit = slotOf(ids, owners->ids[i]) != n2io::kInvalidSlot;
        }
        return !hit;
    }

    bool onOwnerAnchor(const n2io::OwnerAnchorMetadata& /*metadata*/, n2io::Buffer<const PersistentId> anchors) override {
        if (bearing.keyed || !bearing.ownedCells()) {
            return true;
        }
        const auto length = anchors.length();
        for (LengthType i = 0; i < length && !hit; ++i) {
            hit = owners->contains(anchors[i]);
        }
        return !hit;
    }
};

// Whether a keyless unit's records name one of the set in their own scalar
// OwnerRef field: the records array is entered, every array inside a record
// skipped, so the pass costs the records, not their payload.
struct RecordOwnerScan : n2io::FieldVisitor {
    const OwnerSet* owners;
    const char* ownerField;
    std::uint32_t depth = 0;
    bool inOwner = false;
    bool hit = false;

    n2io::Control onFieldBegin(const char* name, n2io::TypeTag, n2io::FieldSemantic, n2io::RefFlags) override {
        inOwner = depth == 1u && std::strcmp(name, ownerField) == 0;
        return hit ? n2io::Control::Stop : n2io::Control::Continue;
    }

    void onFieldEnd() override {
        inOwner = false;
    }

    n2io::Control onArrayBegin(n2io::LengthType) override {
        ++depth;
        return depth == 1u && !hit ? n2io::Control::Continue : n2io::Control::SkipChildren;
    }

    void onArrayEnd() override {
        --depth;
    }

    void onPersistentId(PersistentId v) override {
        hit = hit || (inOwner && owners->contains(v));
    }
};

bool holdsOwnedEntry(const dna3::Fragment& f, n2io::UnitKey unit, const OwnerSet& owners) {
    const n2io::ExactUnitFilter admitted{unit.type, unit.version, unit.id};
    UnitSelector selector;
    selector.owners = &owners;
    selector.bearing = referenceBearing().of(unit.type);
    N2IO_UNUSED(dna3::introspect(f, &selector, &admitted));
    if (selector.hit || selector.bearing.keyed || !selector.bearing.ownedCells() || selector.bearing.recordOwner == nullptr) {
        return selector.hit;
    }
    RecordOwnerScan records;
    records.owners = &owners;
    records.ownerField = selector.bearing.recordOwner;
    N2IO_UNUSED(dna3::introspect(f, &records, &admitted));
    return records.hit;
}

// Every stored cross-object reference must resolve. The reference walk
// visits every schema-declared reference cell, so no column is missed. An
// edge is checked when its unit is admitted and its owner is - the null
// owner being the ownerless entries' (a keyless record's OwnerRef cell
// names the record's own owner and the walk delivers none for it; the
// cell's entry is held to that owner's unit under the scope's verdict on
// the owner, whom the finding names). The
// declared Target domain, then the asset stamp, are checked before
// membership - a wrong-kind or foreign id can still resolve - and either
// finding ends the cell's check whatever the config selects. The
// compositions unit's cells name parts of any asset and are the
// composition tier's past the kind test.
namespace {

// One entry of a declared binding met in the open unit: its owner and the
// members whose cells are set, one bit per member in declaration order.
struct BoundEntry {
    const n2io::DeclaredBinding* binding;
    dna3::PathSubscripts at;
    PersistentId owner;
    std::uint32_t set;
};

struct BoundEntryKey {
    const n2io::DeclaredBinding* binding;
    dna3::PathSubscripts at;

    bool operator==(const BoundEntryKey& other) const {
        return binding == other.binding && impl::sameSubscripts(at, other.at);
    }
};

struct BoundEntryKeyHash {
    std::size_t operator()(const BoundEntryKey& key) const {
        std::size_t seed = std::hash<const n2io::DeclaredBinding*>{}(key.binding);
        N2IO_IGNORE_USELESS_CAST_PUSH
        for (LengthType i = 0; i < key.at.length; ++i) {
            seed = combineHash(seed, static_cast<std::size_t>(key.at.at[i]));
        }
        N2IO_IGNORE_USELESS_CAST_POP
        return seed;
    }
};

// The position in a unit's BoundEntry sequence of each (binding, entry).
using BoundEntryIndex = impl::Map<BoundEntryKey, std::size_t, BoundEntryKeyHash>;

// Every declared reference cell of the walk checked as a reference when
// References or LODClosure is selected (`checksReferences`), and, when
// Values is (`checksBindings`), the cells of a declared binding gathered
// per entry of the open unit and checked at its end: the members set
// together or null together, else BindingIncomplete naming the first unset
// member. A stopped reporter stops the walk.
struct ReferenceCheckVisitor : n2io::ReferenceVisitor {
    const Context* ctx;
    Reporter* reporter;
    const Frame* frame;
    const OwnerSet* owners;
    n2io::DatabaseId databaseId;
    n2io::AssetId assetId;
    bool checksReferences = true;
    bool checksBindings = true;
    const char* unit = nullptr;
    n2io::UnitId unitId = 0u;
    dna3::LODSet placement{impl::kEveryLOD, {}};
    CachedReferrer cachedReferrer{};
    bool unitOpen = true;
    bool compositions = false;
    bool placesEntries = false;
    bool ownerCoincides = false;
    bool ownerRequired = false;
    bool deltaBlocks = false;
    pma::Vector<BoundEntry> boundEntries;
    BoundEntryIndex boundIndex;

    explicit ReferenceCheckVisitor(const pma::PolyAllocator<char>& alloc) :
        boundEntries{impl::makeVec<BoundEntry>(alloc)},
        boundIndex{impl::makeHashed<BoundEntryIndex>(alloc)} {
    }

    void onUnitBegin(n2io::UnitKey key) override {
        unitOpen = unitAdmitted(*ctx, *frame, key.type, key.id);
        compositions = key.type == dna3::units::compositionIdTable;
        const ReferenceBearing::Entry bearing = referenceBearing().of(key.type);
        placesEntries = bearing.placesEntries();
        ownerCoincides = bearing.ownerCoincides();
        ownerRequired = bearing.ownerRequired();
        deltaBlocks = key.type == dna3::units::deltaBlock;
        unit = dna3::unitLabel(key.type, key.version);
        unitId = key.id;
        placement = impl::lodSetOf(frame->sets, impl::partitionedIn(*frame->fragment, key.type), key.id);
        cachedReferrer.read = false;
        boundEntries.clear();
        boundIndex.clear();
    }

    void onUnitEnd() override {
        for (std::size_t i = 0; i < boundEntries.size() && reporter->keepWalking(); ++i) {
            const BoundEntry& entry = boundEntries[i];
            const std::uint32_t every = entry.binding->length >= 32u ? ~0u : (1u << entry.binding->length) - 1u;
            if (entry.set == 0u || entry.set == every) {
                continue;
            }
            std::uint32_t member = 0u;
            while (((entry.set >> member) & 1u) != 0u) {
                ++member;
            }
            Issue issue = makeIssue(IssueCode::BindingIncomplete, unitId, entry.binding->fields[member]);
            issue.unit = unit;
            issue.object = entry.owner;
            issue.index = entry.at.index;
            issue.subIndex = entry.at.subIndex;
            reporter->report(issue);
        }
    }

    void noteBound(PersistentId owner, n2io::ReferenceTopology topology, const n2io::ReferenceMetadata& metadata) {
        assert(metadata.binding->length <= 32u && "a binding's members are one word of bits");
        const BoundEntryKey key{metadata.binding, dna3::subscriptsOf(metadata.path)};
        auto it = boundIndex.find(key);
        if (it == boundIndex.end()) {
            const std::size_t position = boundEntries.size();
            it = boundIndex.emplace(key, position).first;
            boundEntries.push_back(BoundEntry{key.binding, key.at, owner, 0u});
        }
        if (topology == n2io::ReferenceTopology::Null) {
            return;
        }
        for (std::uint32_t member = 0; member < metadata.binding->length; ++member) {
            if (std::strcmp(metadata.binding->fields[member], metadata.field) == 0) {
                boundEntries[it->second].set |= 1u << member;
                return;
            }
        }
    }

    void reportCell(IssueCode code, PersistentId owner, PersistentId ref, const n2io::ReferenceMetadata& metadata) const {
        if (!ctx->config.selects(IssueType::References)) {
            return;
        }
        const dna3::PathSubscripts at = dna3::subscriptsOf(metadata.path);
        Issue issue = makeIssue(code, metadata.unitId, metadata.field);
        issue.object = owner;
        issue.reference = ref;
        issue.index = at.index;
        issue.subIndex = at.subIndex;
        reporter->report(issue);
    }

    // The unit's own entry, and a delta block's column - its deltas driven
    // by no control: a row inside a record or a keyed entry may stand
    // detached.
    void checkOwnerNull(const n2io::ReferenceMetadata& metadata) const {
        const dna3::PathSubscripts at = dna3::subscriptsOf(metadata.path);
        const bool column = deltaBlocks && at.length == 2u && std::strcmp(metadata.field, "controlIds") == 0;
        if (!ctx->config.selects(IssueType::References) || (at.length != 1u && !column)) {
            return;
        }
        Issue issue = makeIssue(IssueCode::RequiredReferenceNull, metadata.unitId, metadata.field);
        issue.unit = unit;
        issue.index = at.index;
        issue.subIndex = column ? at.subIndex : 0u;
        reporter->report(issue);
    }

    bool ownerAdmitted(PersistentId owner) const {
        if (ctx->scope == nullptr) {
            return true;
        }
        if (isNull(owner)) {
            return ctx->nullAdmitted;
        }
        return owners != nullptr ? owners->contains(owner) : ctx->scope->isObjectNeeded(owner);
    }

    void checkOwnerUnit(PersistentId ref, const n2io::ReferenceMetadata& metadata) const {
        if (!ctx->closureChecked || foreignAsset(ref, databaseId, assetId)) {
            return;
        }
        if (wrongKind(ref, metadata)) {
            return;
        }
        const ActivityMap& activity = ctx->activity();
        const auto owned = activity.find(ref);
        if (owned == activity.end() || impl::everyLOD(owned->second.set)) {
            return;
        }
        const n2io::UnitId ownerUnit = owned->second.unit;
        if (ownerUnit == metadata.unitId) {
            return;
        }
        // The scope is asked for an entry that reports alone.
        if (!ownerAdmitted(ref)) {
            return;
        }
        Issue issue = makeIssue(IssueCode::AuxiliaryEntryOutsideOwnerUnit, metadata.unitId, metadata.field);
        issue.unit = unit;
        issue.object = ref;
        issue.index = dna3::subscriptsOf(metadata.path).index;
        issue.subIndex = ownerUnit;
        reporter->report(issue);
    }

    bool onReference(const PersistentId& owner,
                     const PersistentId& ref,
                     n2io::ReferenceTopology topology,
                     const n2io::ReferenceMetadata& metadata) override {
        if (!reporter->keepWalking()) {
            return false;
        }
        if (!unitOpen && !ctx->needsWhole) {
            return true;
        }
        if (unitOpen && checksBindings && metadata.binding != nullptr && ownerAdmitted(owner)) {
            noteBound(owner, topology, metadata);
        }
        if (topology != n2io::ReferenceTopology::Edge || !checksReferences) {
            if (unitOpen && ownerRequired && topology == n2io::ReferenceTopology::Null &&
                n2io::anyOf(metadata.flags, n2io::RefFlags::OwnerRef)) {
                checkOwnerNull(metadata);
            }
            return true;
        }
        if (unitOpen && placesEntries && isNull(owner) && n2io::anyOf(metadata.flags, n2io::RefFlags::OwnerRef)) {
            checkOwnerUnit(ref, metadata);
        }
        const bool admitted = unitOpen && ownerAdmitted(owner);
        if (!admitted && !ctx->needsWhole) {
            return true;
        }
        if (wrongKind(ref, metadata)) {
            if (admitted) {
                reportCell(IssueCode::ReferenceTargetMismatch, owner, ref, metadata);
            }
            return true;
        }
        if (compositions) {
            return true;
        }
        if (foreignAsset(ref, databaseId, assetId)) {
            if (admitted) {
                reportCell(IssueCode::ReferenceForeignAsset, owner, ref, metadata);
            }
            return true;
        }
        if (n2io::anyOf(metadata.flags, n2io::RefFlags::AllowUnresolved)) {
            return true;
        }
        // An OwnerRef cell delivered without an owner has referrer and
        // target coincide where the unit's entries coincide with their
        // owners.
        const bool selfOwned = isNull(owner) && n2io::anyOf(metadata.flags, n2io::RefFlags::OwnerRef) && ownerCoincides;
        checkRef(*ctx,
                 *reporter,
                 ref,
                 metadata,
                 owner,
                 placement,
                 &cachedReferrer,
                 n2io::anyOf(metadata.flags, n2io::RefFlags::CoActive) && !selfOwned,
                 admitted);
        return true;
    }
};

}  // namespace

// An enumerating scope's walk opens only the units holding one of its
// objects (every admitted one when it admits the ownerless entries), in
// the image's unit order - the whole-fragment walk's.
void checkReferencesFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    ReferenceCheckVisitor visitor{ctx.alloc};
    visitor.ctx = &ctx;
    visitor.reporter = &reporter;
    visitor.frame = &frame;
    visitor.checksReferences = ctx.config.selects(IssueType::References) || ctx.closureChecked;
    visitor.checksBindings = ctx.config.selects(IssueType::Values);
    visitor.databaseId = frame.fragment->databaseId();
    visitor.assetId = frame.fragment->assetId();
    visitor.owners = nullptr;
    OwnerSet owners;
    if (ctx.scope == nullptr || ctx.scope->enumerateObjects(&owners).status != Status::Ok || owners.overflow) {
        dna3::introspect(*frame.fragment, &visitor);
        return;
    }
    visitor.owners = &owners;
    if (ctx.needsWhole) {
        dna3::introspect(*frame.fragment, &visitor);
        return;
    }
    const auto& admissions = ctx.admissions[frameIndexOf(ctx, frame)];
    for (std::size_t u = 0; u < admissions.size() && reporter.keepWalking(); ++u) {
        if (!ctx.nullAdmitted && !holdsOwnedEntry(*frame.fragment, admissions[u].unit, owners)) {
            continue;
        }
        const n2io::ExactUnitFilter admitted{admissions[u].unit.type, admissions[u].unit.version, admissions[u].unit.id};
        N2IO_UNUSED(dna3::introspect(*frame.fragment, &visitor, &admitted));
    }
}

// A constraint's target list is a required list and its constrainedJointIds
// cell a required reference: null = an entry that writes nothing.
template<class TCheck, class TView>
void checkConstraintReferences(const Context& ctx,
                               Reporter& reporter,
                               const Frame& frame,
                               const TCheck& check,
                               n2io::UnitType unitType,
                               const char* unit,
                               std::uint32_t chunk,
                               const TView& view) {
    const auto ids = view.ids();
    check(unitType, unit, "targetJointIds", chunk, ids, view.targetJointIds());
    if (!unitAdmitted(ctx, frame, unitType, chunk)) {
        return;
    }
    const auto constrained = view.constrainedJointIds();
    forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType s) {
        if (isNull(ids[s]) || !isNull(idAt(constrained, s))) {
            return;
        }
        Issue issue = makeIssue(IssueCode::RequiredReferenceNull, chunk, "constrainedJointIds");
        issue.unit = unit;
        issue.object = ids[s];
        issue.index = s;
        reporter.report(issue);
    });
}

void checkRequiredReferencesFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    const auto check = [&](n2io::UnitType unitType,
                           const char* unit,
                           const char* field,
                           std::uint32_t chunk,
                           n2io::Buffer<const PersistentId> ids,
                           n2io::Buffer<n2io::Buffer<const PersistentId>> lists) {
        if (!unitAdmitted(ctx, frame, unitType, chunk)) {
            return;
        }
        forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType s) {
            if (isNull(ids[s])) {
                return;
            }
            const auto list = impl::rowOf(lists, s);
            const auto length = list.length();
            for (LengthType k = 0; k < length && reporter.keepWalking(); ++k) {
                if (!isNull(list[k])) {
                    continue;
                }
                Issue issue = makeIssue(IssueCode::RequiredReferenceNull, chunk, field);
                issue.unit = unit;
                issue.object = ids[s];
                issue.index = s;
                issue.subIndex = k;
                reporter.report(issue);
            }
        });
    };
    for (const auto chunk : frame.chunkIds) {
        if (!reporter.keepWalking()) {
            break;
        }
        const auto twists = f.twists(chunk);
        check(dna3::units::twistIdTable, "twists", "inputJointIds", chunk, twists.ids(), twists.inputJointIds());
        check(dna3::units::twistIdTable, "twists", "outputJointIds", chunk, twists.ids(), twists.outputJointIds());
        const auto swings = f.swings(chunk);
        check(dna3::units::swingIdTable, "swings", "inputJointIds", chunk, swings.ids(), swings.inputJointIds());
        check(dna3::units::swingIdTable, "swings", "outputJointIds", chunk, swings.ids(), swings.outputJointIds());
        const auto poses = f.rbfPoses(chunk);
        check(dna3::units::rbfPoseIdTable, "rbfPoses", "inputControlIds", chunk, poses.ids(), poses.inputControlIds());
        check(dna3::units::rbfPoseIdTable, "rbfPoses", "outputRBFControlIds", chunk, poses.ids(), poses.outputRBFControlIds());
        const auto operations = f.mlOperations(chunk);
        check(dna3::units::mlOperationIdTable,
              "mlOperations",
              "meshRegionIds",
              chunk,
              operations.ids(),
              operations.meshRegionIds());
        checkConstraintReferences(ctx,
                                  reporter,
                                  frame,
                                  check,
                                  dna3::units::transformConstraintIdTable,
                                  "transformConstraints",
                                  chunk,
                                  f.transformConstraints(chunk));
        checkConstraintReferences(ctx,
                                  reporter,
                                  frame,
                                  check,
                                  dna3::units::directionConstraintIdTable,
                                  "directionConstraints",
                                  chunk,
                                  f.directionConstraints(chunk));
    }
}

// An entry ObjectActiveBeyondUse looks at: one a Partitioned table's chunk
// places at some LOD.
bool checkedForUse(const dna3::LODSet& set) {
    return impl::anyLOD(set) && !impl::everyLOD(set);
}

// Whether a scope may admit an entry ObjectActiveBeyondUse looks at: one of
// its enumerated objects, or - when it keeps no listing within the budget -
// a unit it admits, is one.
bool admitsUseSubject(const Context& ctx) {
    OwnerSet objects;
    if (ctx.scope->enumerateObjects(&objects).status == Status::Ok && !objects.overflow) {
        const ActivityMap& activity = ctx.activity();
        for (std::size_t i = 0; i < objects.numIds; ++i) {
            const auto found = activity.find(objects.ids[i]);
            if (found != activity.end() && checkedForUse(found->second.set)) {
                return true;
            }
        }
        return false;
    }
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        const auto& admissions = ctx.admissions[fx];
        for (std::size_t u = 0; u < admissions.size(); ++u) {
            const n2io::UnitKey& unit = admissions[u].unit;
            if (referenceBearing().of(unit.type).keyed &&
                checkedForUse(impl::lodSetOf(frame.sets, impl::partitionedIn(*frame.fragment, unit.type), unit.id))) {
                return true;
            }
        }
    }
    return false;
}

// Whether the walk raises every object's need: the frames are the asset
// whole, and an entry ObjectActiveBeyondUse checks may be admitted.
bool raisesNeeds(const Context& ctx) {
    return ctx.closureChecked && holdsWholeAsset(ctx) && (ctx.scope == nullptr || admitsUseSubject(ctx));
}

// Every entry ObjectActiveBeyondUse checks by its own activity, on the
// axis, against the need the walk raised for it: reported where the entry
// is active at its need and a LOD above it.
void checkObjectUse(const Context& ctx, Reporter& reporter) {
    if (!ctx.setsChecked) {
        return;
    }
    const ActivityMap& activity = ctx.activity();
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        reporter.setFrame(*frame.fragment);
        auto visit = [&](const n2io::KeyTableMetadata& metadata,
                         n2io::Buffer<const PersistentId> ids,
                         n2io::Buffer<n2io::Buffer<const char>> /*names*/,
                         n2io::KeyColumns /*references*/) -> bool {
            if (!metadata.partitioned) {
                return reporter.keepWalking();
            }
            const dna3::LODSet set = entryActivity(frame, metadata.unitId);
            if (!checkedForUse(set) || !unitAdmitted(ctx, frame, metadata.unit, metadata.unitId)) {
                return reporter.keepWalking();
            }
            forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType s) {
                if (isNull(ids[s])) {
                    return;
                }
                const auto found = activity.find(ids[s]);
                if (found == activity.end() || !checkedForUse(found->second.set) || !found->second.needed) {
                    return;
                }
                if (!set.activeAt(found->second.need) || set.span.last <= found->second.need) {
                    return;
                }
                Issue issue = makeIssue(IssueCode::ObjectActiveBeyondUse, metadata.unitId, nullptr);
                issue.severity = Severity::Warning;
                issue.unit = metadata.table;
                issue.object = ids[s];
                issue.index = s;
                issue.subIndex = found->second.need;
                reporter.report(issue);
            });
            return reporter.keepWalking();
        };
        N2IO_UNUSED(impl::forEachKeyTable(*frame.fragment, visit));
    }
}

}  // namespace

void checkReferences(Context& ctx, Reporter& reporter) {
    ctx.needsWhole = raisesNeeds(ctx);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        checkReferencesFrame(ctx, reporter, ctx.frames[fx]);
        if (ctx.config.selects(IssueType::References)) {
            checkRequiredReferencesFrame(ctx, reporter, ctx.frames[fx]);
        }
    }
    if (ctx.needsWhole && reporter.keepWalking()) {
        checkObjectUse(ctx, reporter);
    }
}

namespace {

// Every schema-declared OwnedList column lists records exactly once across the
// validated frames: a listed null is a hole in a sequence, an unlisted
// record of an owned kind is an orphan, a record listed twice is shared.

struct OwnsColumn {
    n2io::ObjectType owned;
    const char* field;
};

struct OwnsColumns : n2io::SchemaVisitor {
    pma::Vector<OwnsColumn> columns;

    explicit OwnsColumns(const pma::PolyAllocator<char>& alloc) :
        columns{impl::makeVec<OwnsColumn>(alloc)} {
    }

    void onFieldBegin(const n2io::FieldMetadata& metadata) override {
        if (metadata.semantic == n2io::FieldSemantic::Reference && n2io::anyOf(metadata.flags, n2io::RefFlags::OwnedList)) {
            columns.push_back(OwnsColumn{metadata.targetObjectType, metadata.field});
        }
    }

    const OwnsColumn* owning(n2io::ObjectType owned) const {
        for (std::size_t i = 0; i < columns.size(); ++i) {
            if (columns[i].owned == owned) {
                return &columns[i];
            }
        }
        return nullptr;
    }
};

struct Listing {
    LengthType numListings;
    PersistentId second;
};
using Listings = pma::UnorderedMap<PersistentId, Listing>;

// OwnedList cells of one frame: a null cell reports as a hole, a wrong-kind
// one is passed over, the rest tally listings. A key-parallel cell with no
// owner - a slot holding no id - is not read; a keyless unit's list is,
// its owner null.
struct ListingCensus : n2io::ReferenceVisitor {
    Reporter* reporter;
    Listings* listings;

    bool onReference(const PersistentId& owner,
                     const PersistentId& ref,
                     n2io::ReferenceTopology /*topology*/,
                     const n2io::ReferenceMetadata& metadata) override {
        if (!n2io::anyOf(metadata.flags, n2io::RefFlags::OwnedList) ||
            (isNull(owner) && metadata.disposition == n2io::Disposition::KeyParallel)) {
            return true;
        }
        if (isNull(ref)) {
            Issue issue = makeIssue(IssueCode::OwnershipListing, metadata.unitId, metadata.field);
            issue.object = owner;
            const dna3::PathSubscripts at = dna3::subscriptsOf(metadata.path);
            issue.index = at.index;
            issue.subIndex = at.subIndex;
            reporter->report(issue);
            return reporter->keepWalking();
        }
        if (wrongKind(ref, metadata)) {
            return true;
        }
        const Listing unlisted{0u, PersistentId{}};
        auto inserted = listings->emplace(ref, unlisted);
        auto& listing = inserted.first->second;
        if (listing.numListings == 1u) {
            listing.second = owner;
        }
        ++listing.numListings;
        return true;
    }
};

}  // namespace

void checkOwnership(const Context& ctx, Reporter& reporter) {
    OwnsColumns columns{ctx.alloc};
    N2IO_UNUSED(dna3::introspect(&columns));
    if (columns.columns.empty()) {
        return;
    }
    auto listings = impl::makeHashed<Listings>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        ListingCensus census;
        census.reporter = &reporter;
        census.listings = &listings;
        N2IO_UNUSED(dna3::introspect(f, &census));
    }
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        auto visit = [&](const n2io::KeyTableMetadata& metadata,
                         n2io::Buffer<const PersistentId> ids,
                         n2io::Buffer<n2io::Buffer<const char>> /*names*/,
                         n2io::KeyColumns /*references*/) -> bool {
            const OwnsColumn* column = columns.owning(metadata.assigns);
            if (column == nullptr) {
                return true;
            }
            const auto length = ids.length();
            for (LengthType i = 0; i < length && reporter.keepWalking(); ++i) {
                if (isNull(ids[i])) {
                    continue;
                }
                const auto listing = listings.find(ids[i]);
                if (listing != listings.end() ? listing->second.numListings == 1u : !holdsWholeAsset(ctx)) {
                    continue;
                }
                Issue issue = makeIssue(IssueCode::OwnershipListing, metadata.partitioned ? metadata.unitId : 0u, column->field);
                issue.object = ids[i];
                issue.reference = listing == listings.end() ? PersistentId{} : listing->second.second;
                issue.index = i;
                reporter.report(issue);
            }
            return reporter.keepWalking();
        };
        N2IO_UNUSED(impl::forEachKeyTable(f, visit));
    }
}

}  // namespace validation

}  // namespace dna3algo
