// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// dna3 introspection, templated impl of the public `dna3/Introspect.h`:
// authors instantiate `dna3::ext::introspect<TSchema>` from their .cpp.
//
// The SCOPE-DRIVER layer: the visitor TYPE selects the operation
// (FieldVisitor / ReferenceVisitor / TableVisitor read; ReferenceEditor /
// TableEditor edit; SchemaVisitor over the declarations alone), the
// n2io::ImageFilter the fragment's units in scope, and each overload binds
// the scope to the generic n2io walks
// (FieldWalk / ReferencePolicy / TableWalk over the ValueWalk kernel),
// shared with the diff machinery so one-sided walks never drift.

#ifndef DNA3_EXTENSION_AUTHOR
    #error "<dna3/IntrospectImpl.h> is for extension AUTHORS only. Link the DNA3::extension_api CMake target to opt in."
#endif

#include "dna3/Backing.h"
#include "dna3/EnumReflect.h"
#include "dna3/FiltersImpl.h"
#include "dna3/Fragment.h"
#include "dna3/Introspect.h"
#include "dna3/Macros.h"

#include <n2io/Buffer.h>
#include <n2io/ByteOrderSwap.h>
#include <n2io/FieldWalk.h>
#include <n2io/Filter.h>
#include <n2io/Flags.h>
#include <n2io/Image.h>
#include <n2io/Macros.h>
#include <n2io/ReferencePolicy.h>
#include <n2io/Schema.h>
#include <n2io/SchemaWalk.h>
#include <n2io/TableWalk.h>
#include <n2io/TypeDefs.h>
#include <n2io/Types.h>
#include <n2io/Utils.h>

#include <cassert>
#include <cstddef>
#include <cstdint>

namespace dna3 {
namespace impl {

// The walks' own detector beside n2io::UnitDispatchDetector, a measured
// exception: sharing that one's forUnit instantiation takes the inlined
// detection out of Fragment::enumerate, which then costs 32 to 40 percent
// more instructions (callgrind, gcc-11 -O3).
struct KnownUnitDispatcher {
    template<class TUnit>
    void operator()() {
    }
};

// Whether TSchema declares the unit at `idx`, by dispatch detection: the
// schema walk of one unit enters through the same forUnit table, so no
// fold of it answers cheaper.
template<class TSchema>
inline bool knownUnit(const n2io::Index& idx) {
    KnownUnitDispatcher known;
    return TSchema::forUnit(idx.type, idx.version, known);
}

// What a call leaves to another pass, the same for a value walk over
// TSchema and for the schema walk of a fragment. Whole: nothing - every
// unit is the call's own, a value walk taking one TSchema does not declare
// as a foreign unit. Base: what an attached extension declares - the schema
// walk then hands what `introspect(sink)` hands with no fragment. Delta:
// all an attached extension does not declare - a value walk passes such a
// unit by unframed.
enum class Pass : std::uint8_t {
    Whole,
    Base,
    Delta
};

// The schema walk of the schemas `frag` is read under, the part `pass`
// names, over the declarations `filter` admits for `frag`'s partition
// (SchemaScope).
DNA3API Result introspect(const Fragment& frag, n2io::SchemaVisitor& sink, Pass pass, const n2io::ImageFilter* filter = nullptr);

// `type` is the fold's, held by value: no call can change it.
struct UnitRecordsOfType {
    UnitDeclarations* declarations;
    n2io::UnitType type;

    template<class TUnit>
    void operator()() {
        if (TUnit::type() == type) {
            declarations->onUnitBegin(n2io::walk::unitMetadataOf<TUnit>());
        }
    }
};

// The unit records of `declarations->type` TSchema's schema walk hands, in
// its order, handed to `declarations`, never null: the walk's fold by its
// own record function (n2io::walk::unitMetadataOf), the declared trees left
// out, a record of another type passed by ahead of onUnitBegin.
template<class TSchema>
inline void foldUnitRecords(UnitDeclarations* declarations) {
    UnitRecordsOfType records{declarations, declarations->type};
    TSchema::forEachUnit(records);
}

// The attached extensions' declarations folded for the unit in hand, once
// per span of a (type, version) - adjacent in the table's order - so a walk
// over a partition asks the extensions per span, never per unit, and not at
// all while it meets no unit its own schema lacks.
struct DNA3API_TYPE AttachedUnitDeclarations {
    const n2io::ResidentImage* image;
    bool folded;
    n2io::UnitType type;
    n2io::VersionType version;
    bool declared;
    // The fold's UnitDeclarations::typeDeclared and declaration, of the base
    // schema's walk where no attached extension declares the type.
    bool typeDeclared;
    n2io::UnitMetadata declaration;

    explicit AttachedUnitDeclarations(const Fragment& frag) :
        AttachedUnitDeclarations{ext::image(&frag)} {
    }

    // The extensions attached to the fragment `image_` backs.
    explicit AttachedUnitDeclarations(const n2io::ResidentImage* image_) :
        image{image_},
        folded{false},
        type{},
        version{},
        declared{false},
        typeDeclared{false},
        declaration{} {
    }

    // Whether an attached extension declares the units of (`unitType`,
    // `unitVersion`).
    bool declares(n2io::UnitType unitType, n2io::VersionType unitVersion) {
        if (!folded || unitType != type || unitVersion != version) {
            fold(unitType, unitVersion);
        }
        return declared;
    }

    // The query of a unit under its declaration: TSchema's of its (type,
    // version), else the fold's - an attached extension's of the pair, else
    // the type's at another version - else none.
    template<class TSchema>
    n2io::UnitQuery queryOf(n2io::UnitType unitType,
                            n2io::VersionType unitVersion,
                            n2io::UnitId id,
                            n2io::AssetId assetId,
                            n2io::FragmentId fragmentId,
                            n2io::FlagsType flags,
                            const n2io::IndexTable* table) {
        n2io::UnitMetadata own{};
        if (n2io::unitMetadataOf<TSchema>(unitType, unitVersion, &own)) {
            return n2io::UnitQuery{unitType, unitVersion, id, assetId, fragmentId, flags, &own, table};
        }
        if (!folded || unitType != type || unitVersion != version) {
            fold(unitType, unitVersion);
        }
        return n2io::UnitQuery{unitType,
                               unitVersion,
                               id,
                               assetId,
                               fragmentId,
                               flags,
                               typeDeclared ? &declaration : nullptr,
                               table};
    }

    template<class TSchema>
    n2io::UnitQuery queryOf(const n2io::Index& idx, const n2io::IndexTable* table) {
        return queryOf<TSchema>(idx.type, idx.version, idx.id, idx.assetId, idx.fragmentId, idx.flags, table);
    }

    // `filter`'s ask of `unit`, a query n2io formed under no declaration of
    // the base schema (flags::Unknown), under the declaration queryOf states.
    // Out of line: the query's frame in a scope's inline ask costs every
    // unit of the walk (an evict of every unit, 85 units: 1,110
    // instructions; callgrind, gcc-11 -O3).
    DNA3API_MEMBER bool isAttachedUnitNeeded(const n2io::ImageFilter* filter,
                                             const n2io::UnitQuery& unit,
                                             const n2io::FilterContext* context);

    // Out of line: the fold and the dispatcher chain in the per-unit body's
    // frame cost every unit of the walk, the base schema's included
    // (measured, gcc-11 -O3).
    DNA3API_MEMBER void fold(n2io::UnitType unitType, n2io::VersionType unitVersion);
};

template<class TSchema>
inline bool passedBy(const n2io::Index& idx, AttachedUnitDeclarations& attached, Pass pass) {
    if (knownUnit<TSchema>(idx)) {
        return false;
    }
    return pass == Pass::Delta || (pass == Pass::Base && attached.declares(idx.type, idx.version));
}

// A read's walk verdict over one partition: Cancelled when the visitor
// stopped, `data` the partition's skipped units, those behind the stop
// included - a stop ends the events, not the count; else UnitNotResident
// with the skipped count; else Ok. The public reads report it through
// asRead, a stop being the visitor's own.
inline Result readVerdict(bool stopped, n2io::SizeType skipped) {
    if (stopped) {
        return Result{Status::Cancelled, skipped};
    }
    return skipped != 0u ? Result{Status::UnitNotResident, skipped} : Result{};
}

inline Result asRead(const Result& verdict) {
    if (verdict.status != Status::Cancelled) {
        return verdict;
    }
    return verdict.data != 0u ? Result{Status::UnitNotResident, verdict.data} : Result{};
}

// The mutable-scope gate shared by the edit walks: refuses before any
// event fires.
inline Result requireMutable(Fragment* f, n2io::ResidentImage*& image) {
    if (f == nullptr) {
        return Result{Status::NullArgument, 0};
    }
    image = ext::image(f);
    if ((image->traits() & n2io::traits::Mutable) == 0u) {
        return Result{Status::ImmutableBacking, 0};
    }
    return Result{};
}

// The edit capability's cell sink: builds ReferenceMetadata, collects the
// editor's verdict and writes a Null into the cell at once, marking the
// unit dirty. An AllowUnresolved cell is not offered - the schema fact
// outranks any verdict, so none is taken. Cancel stops the walk.
struct ReferenceEditorSink {
    n2io::ReferenceEditor* sink;
    n2io::UnitId unitId;
    n2io::ResidentImage* image;
    n2io::SizeType nulled;
    bool stopped;
    n2io::ReferenceMetadata metadata;
    bool unresolvedColumn;  // AllowUnresolved cells are no edges

    ReferenceEditorSink(n2io::ReferenceEditor* sink_, n2io::UnitId unitId_, n2io::ResidentImage* image_) :
        sink(sink_),
        unitId(unitId_),
        image(image_),
        nulled(0),
        stopped(false),
        metadata(),
        unresolvedColumn(false) {
    }

    void column(const n2io::ReferenceMetadata& facts) {
        metadata = facts;
        metadata.unitId = unitId;
        unresolvedColumn = n2io::anyOf(facts.flags, n2io::RefFlags::AllowUnresolved);
    }

    bool cell(n2io::PersistentId owner, n2io::PersistentId& ref, const n2io::PathComponent& component) {
        if (unresolvedColumn) {
            return true;
        }
        DNA3_IGNORE_DANGLING_POINTER_PUSH
        metadata.path = &component;
        DNA3_IGNORE_DANGLING_POINTER_POP
        const n2io::ReferenceAction action = sink->onEdge(owner, ref, metadata);
        if (action == n2io::ReferenceAction::Cancel) {
            stopped = true;
            return false;
        }
        if (action == n2io::ReferenceAction::Null) {
            ref = n2io::PersistentId{};
            N2IO_IGNORE_USELESS_CAST_PUSH
            n2io::impl::markDirty(image, static_cast<n2io::AbsOffType>(reinterpret_cast<const char*>(&ref) - image->get(0)));
            N2IO_IGNORE_USELESS_CAST_POP
            ++nulled;
        }
        return true;
    }
};

// Scope READ projection: a false-returning visitor's verdict, carried in
// `keepWalking`, ends the walk across the scope's units.
template<class TSchema>
struct ReferenceReadPartitionBody {
    const n2io::Image* image;
    n2io::ReferenceVisitor* sink;
    bool keepWalking;
    AttachedUnitDeclarations attached;
    Pass pass;

    void operator()(const n2io::Index& idx) {
        if (!keepWalking || passedBy<TSchema>(idx, attached, pass)) {
            return;
        }
        n2io::walk::ReferenceVisitorSink cells{sink, idx.id};
        N2IO_UNUSED(n2io::walk::referenceUnitBody<TSchema>(idx, image, cells, *sink));
        keepWalking = cells.keepWalking;
    }
};

// Scope EDIT projection over the units TSchema declares, writing in place;
// a resident unit it does not declare is passed by unframed, its reference
// cells unseen. Cancel crosses unit boundaries: no further events.
template<class TSchema>
struct ReferenceEditPartitionBody {
    n2io::ResidentImage* image;
    n2io::ReferenceEditor* sink;
    n2io::SizeType nulled;
    bool stopped;

    void operator()(const n2io::Index& idx) {
        if (stopped || !knownUnit<TSchema>(idx)) {
            return;
        }
        ReferenceEditorSink cells{sink, idx.id, image};
        N2IO_UNUSED(n2io::walk::referenceUnitBody<TSchema>(idx, image, cells, *sink));
        nulled += cells.nulled;
        stopped = cells.stopped;
    }
};

// The admitted Ready units of a pass, counted before any write: `numUnits`
// it does not edit - Whole what TSchema does not declare, Base what neither
// TSchema nor an attached extension declares, Delta nothing - `numRefused`
// of them whose query under the attached declarations carries no
// n2io::flags::Derived, which a verb refuses, and `numEdited` the units it
// edits. A declared unit counts as edited whether or not the eviction takes
// it: a filtered edit whose scope admits only an attached extension's
// Derived unit evicts it and edits nothing.
template<class TSchema>
struct UndeclaredUnits {
    AttachedUnitDeclarations attached;
    Pass pass;
    n2io::SizeType numUnits;
    n2io::SizeType numRefused;
    n2io::SizeType numEdited;

    void operator()(const n2io::Index& idx) {
        if (knownUnit<TSchema>(idx) || (pass == Pass::Base && attached.declares(idx.type, idx.version))) {
            ++numEdited;
            return;
        }
        ++numUnits;
        if ((attached.queryOf<TSchema>(idx, nullptr).flags & n2io::flags::Derived) == 0u) {
            ++numRefused;
        }
    }
};

template<class TSchema>
inline UndeclaredUnits<TSchema> undeclaredUnits(const Fragment& frag, const n2io::ImageFilter* filter, Pass pass) {
    UndeclaredUnits<TSchema> units{AttachedUnitDeclarations{frag}, pass, 0u, 0u, 0u};
    if (pass == Pass::Delta) {
        return units;
    }
    const FragmentScope scoped{frag, filter};
    N2IO_UNUSED(
        n2io::walk::forEachPartitionUnit<TSchema>(ext::image(&frag), frag.assetId(), frag.fragmentId(), scoped.scope(), units));
    return units;
}

// Whether `frag` holds a Ready unit whose query carries n2io::flags::Derived
// and n2io::flags::Unknown - a Derived unit neither the base schema nor an
// attached extension declares at its version - over the whole fragment: a
// verb editing any unit of it then evicts every Derived unit of the
// fragment, declared or not, moving the store - a Derived unit may be made
// from any unit of its fragment and no build knows the edges between Derived
// units it does not declare. The one question of whether that eviction
// runs: the Python binding's write-root choice asks this enumerate under
// this filter through the public API.
inline bool holdsUndeclaredDerivedUnit(const Fragment& frag) {
    struct ReadyUnit final : n2io::Enumerator {
        bool held = false;

        bool visit(n2io::Unit unit) override {
            held = unit.status() == n2io::UnitStatus::Ready;
            return !held;
        }
    };
    const n2io::UnitFlagsFilter undeclaredDerived{n2io::flags::Derived | n2io::flags::Unknown, n2io::flags::None};
    ReadyUnit ready;
    N2IO_UNUSED(frag.enumerate(&ready, &undeclaredDerived));
    return ready.held;
}

template<class TSchema>
struct IntrospectPartitionBody {
    const n2io::Image* image;
    n2io::FieldVisitor* sink;
    bool stopped;  // a Stop inside one unit ends the walk: no further unit is entered
    AttachedUnitDeclarations attached;
    Pass pass;

    void operator()(const n2io::Index& idx) {
        if (stopped || passedBy<TSchema>(idx, attached, pass)) {
            return;
        }
        stopped = !n2io::walk::fieldUnitBody<TSchema>(idx, image, *sink);
    }
};

template<class TSchema>
inline Result introspect(const Fragment& frag, n2io::FieldVisitor& sink, const n2io::ImageFilter* filter, Pass pass) {
    const FragmentScope scoped{frag, filter};
    if (scoped.answersUnheld(frag)) {
        return Result{Status::UnitNotResident, 0u};
    }
    const n2io::ResidentImage* image = ext::image(&frag);
    IntrospectPartitionBody<TSchema> body{image, &sink, false, AttachedUnitDeclarations{frag}, pass};
    const auto skipped =
        n2io::walk::forEachPartitionUnit<TSchema>(image, frag.assetId(), frag.fragmentId(), scoped.scope(), body);
    return readVerdict(body.stopped, skipped);
}

template<class TSchema>
inline Result introspect(const Fragment& frag, n2io::ReferenceVisitor& sink, const n2io::ImageFilter* filter, Pass pass) {
    const FragmentScope scoped{frag, filter};
    if (scoped.answersUnheld(frag)) {
        return Result{Status::UnitNotResident, 0u};
    }
    const n2io::ResidentImage* image = ext::image(&frag);
    ReferenceReadPartitionBody<TSchema> body{image, &sink, true, AttachedUnitDeclarations{frag}, pass};
    const auto skipped =
        n2io::walk::forEachPartitionUnit<TSchema>(image, frag.assetId(), frag.fragmentId(), scoped.scope(), body);
    return readVerdict(!body.keepWalking, skipped);
}

template<class TSchema>
inline Result introspect(n2io::UnitType type, n2io::VersionType version, n2io::SchemaVisitor& sink) {
    n2io::walk::SchemaUnitDispatcher<n2io::SchemaVisitor> dispatch{&sink};
    return TSchema::forUnit(type, version, dispatch) ? Result{} : Result{Status::UnknownUnit, 0};
}

// The declarations a schema walk visits: those `filter` needs a unit of at
// some id - the range [0, kLastUnitId] - of one of the `length` partitions
// of `fragments`; every one under a null filter. `range` is the filter's
// keyRange(): a declaration whose keys all sort below its first key or
// above its last is refused, and a range of one key admits that key's
// declaration, without asking the filter; any other is asked about.
struct SchemaScope {
    const n2io::ImageFilter* filter;
    n2io::UnitKeyRange range;
    const Fragment* const* fragments;
    std::size_t length;

    SchemaScope(const n2io::ImageFilter* filter_, const Fragment* const* fragments_, std::size_t length_) :
        filter{filter_},
        range{filter_ != nullptr ? filter_->keyRange() : n2io::everyUnitKey()},
        fragments{fragments_},
        length{length_} {
    }

    // Asked under a filter alone.
    bool admits(n2io::UnitType unitType, n2io::VersionType unitVersion) const {
        if (n2io::UnitKey{unitType, unitVersion, n2io::kLastUnitId} < range.first ||
            range.last < n2io::UnitKey{unitType, unitVersion, 0u}) {
            return false;
        }
        if (range.first == range.last) {
            return length != 0u;
        }
        for (std::size_t i = 0; i < length; ++i) {
            const FragmentContext context{*fragments[i]};
            if (filter->isUnitRangeNeeded(n2io::UnitRangeQuery{unitType,
                                                               unitVersion,
                                                               0u,
                                                               n2io::kLastUnitId,
                                                               fragments[i]->assetId(),
                                                               fragments[i]->fragmentId()},
                                          &context)) {
                return true;
            }
        }
        return false;
    }
};

struct ScopedSchemaUnitDispatcher {
    n2io::SchemaVisitor* sink;
    const SchemaScope* scope;

    template<class TUnit>
    void operator()() {
        if (scope->admits(TUnit::type(), TUnit::version())) {
            n2io::walk::schemaUnitBody<TUnit>(*sink);
        }
    }
};

// A null filter's walk takes the plain dispatcher: the scope would ask
// about every declaration only to admit it.
template<class TSchema>
inline Result introspect(n2io::SchemaVisitor& sink, const SchemaScope& scope) {
    if (scope.filter == nullptr) {
        n2io::walk::SchemaUnitDispatcher<n2io::SchemaVisitor> dispatch{&sink};
        TSchema::forEachUnit(dispatch);
        return Result{};
    }
    ScopedSchemaUnitDispatcher dispatch{&sink, &scope};
    TSchema::forEachUnit(dispatch);
    return Result{};
}

template<class TSchema>
inline Result introspect(n2io::SchemaVisitor& sink) {
    return introspect<TSchema>(sink, SchemaScope{nullptr, nullptr, 0u});
}

template<class TSchema>
struct TablePartitionBody {
    const n2io::ResidentImage* image;
    n2io::TableVisitor* sink;
    n2io::walk::WalkStop stop;

    void operator()(const n2io::Index& idx) {
        if (stop != n2io::walk::WalkStop::None) {
            return;
        }
        n2io::walk::TableUnitEventsFinder finder{nullptr};
        if (TSchema::forUnit(idx.type, idx.version, finder)) {
            stop = finder.result(image, idx.id, idx.offset(image->get(0)), *sink);
        }
    }
};

// The table read fires for TSchema's units alone, so every pass is the
// one walk.
template<class TSchema>
inline Result introspect(const Fragment& frag, n2io::TableVisitor& sink, const n2io::ImageFilter* filter, Pass pass) {
    N2IO_UNUSED(pass);
    const FragmentScope scoped{frag, filter};
    if (scoped.answersUnheld(frag)) {
        return Result{Status::UnitNotResident, 0u};
    }
    const n2io::ResidentImage* image = ext::image(&frag);
    TablePartitionBody<TSchema> body{image, &sink, n2io::walk::WalkStop::None};
    const auto skipped =
        n2io::walk::forEachPartitionUnit<TSchema>(image, frag.assetId(), frag.fragmentId(), scoped.scope(), body);
    if (body.stop == n2io::walk::WalkStop::Diverged) {
        return Result{Status::CorruptUnit, 0u};
    }
    return readVerdict(body.stop != n2io::walk::WalkStop::None, skipped);
}

// The reference edit over the admitted units TSchema declares, the rest
// passed by once the pass's refusal is checked: Cancelled with the nulls
// made when the editor stopped, else UnitNotResident with the skipped
// count, else Ok with the nulls made.
template<class TSchema>
inline Result introspect(Fragment* f, n2io::ReferenceEditor& sink, const n2io::ImageFilter* filter, Pass pass) {
    n2io::ResidentImage* image = nullptr;
    const Result gate = requireMutable(f, image);
    if (!gate) {
        return gate;
    }
    const FragmentScope scoped{*f, filter};
    if (scoped.answersUnheld(*f)) {
        return Result{Status::UnitNotResident, 0u};
    }
    const auto undeclared = undeclaredUnits<TSchema>(*f, filter, pass);
    if (undeclared.numRefused != 0u) {
        return Result{Status::UnknownUnit, undeclared.numRefused};
    }
    if (undeclared.numEdited != 0u && holdsUndeclaredDerivedUnit(*f)) {
        const n2io::UnitFlagsFilter derived{n2io::flags::Derived, n2io::flags::None};
        N2IO_UNUSED(f->evict(&derived));
        image = ext::image(f);
    }
    ReferenceEditPartitionBody<TSchema> body{image, &sink, 0, false};
    const auto skipped = n2io::walk::forEachPartitionUnit<TSchema>(image, f->assetId(), f->fragmentId(), scoped.scope(), body);
    if (body.stopped) {
        return Result{Status::Cancelled, body.nulled};
    }
    return skipped != 0u ? Result{Status::UnitNotResident, skipped} : Result{Status::Ok, body.nulled};
}

// Type-major over the schema: a resident unit the schema does not know is
// never visited (the reference edit refuses it: a table edit is per table,
// a null sweep is whole or nothing).
template<class TSchema>
inline Result introspect(Fragment* f, n2io::TableEditor& sink, const n2io::ImageFilter* filter) {
    n2io::ResidentImage* image = nullptr;
    const Result gate = requireMutable(f, image);
    if (!gate) {
        return gate;
    }
    const FragmentScope scoped{*f, filter};
    if (scoped.answersUnheld(*f)) {
        return Result{Status::UnitNotResident, 0u};
    }
    n2io::walk::TableEditTypeWalk walk{image, f->assetId(), f->fragmentId(), scoped.scope(), &sink, n2io::walk::WalkStop::None};
    TSchema::forEachUnit(walk);
    assert(!scoped.unanswered() && "TableEditor: a structural edit through the view keeps the LOD sets within the Descriptor");
    return walk.stop == n2io::walk::WalkStop::None ? Result{} : Result{Status::Cancelled, 0};
}

}  // namespace impl

namespace ext {

// Schema-parameterised introspection: authors wrap it from their .cpp and
// expose concrete functions to consumers, e.g.
//
//     dna3::Result my_extension::introspect(const dna3::Fragment& f,
//                                           n2io::FieldVisitor* sink,
//                                           const n2io::ImageFilter* filter) {
//         return dna3::ext::introspect<MySchema>(f, sink, filter);
//     }
//
// Each unit dispatches through TSchema's `forUnit`, so extension Units
// participate alongside base Units. The overload set mirrors the public
// surface, its null verdict included: a null sink, and a null fragment on
// an editing walk, is NullArgument, no events fired.

template<class TSchema>
inline Result introspect(const Fragment& f, n2io::FieldVisitor* sink, const n2io::ImageFilter* filter) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return dna3::impl::asRead(dna3::impl::introspect<TSchema>(f, *sink, filter, dna3::impl::Pass::Whole));
}

template<class TSchema>
inline Result introspect(const Fragment& f, n2io::ReferenceVisitor* sink, const n2io::ImageFilter* filter) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return dna3::impl::asRead(dna3::impl::introspect<TSchema>(f, *sink, filter, dna3::impl::Pass::Whole));
}

template<class TSchema>
inline Result introspect(n2io::UnitType type, n2io::VersionType version, n2io::SchemaVisitor* sink) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return dna3::impl::introspect<TSchema>(type, version, *sink);
}

template<class TSchema>
inline Result introspect(n2io::SchemaVisitor* sink) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return dna3::impl::introspect<TSchema>(*sink);
}

template<class TSchema>
inline Result introspect(const Fragment& f, n2io::TableVisitor* sink, const n2io::ImageFilter* filter) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return dna3::impl::asRead(dna3::impl::introspect<TSchema>(f, *sink, filter, dna3::impl::Pass::Whole));
}

// The eviction reads the base schema and the extensions `f` attaches,
// never TSchema: where `f` does not attach TSchema, a unit TSchema alone
// declares is Derived by its entry's bit.
template<class TSchema>
inline Result introspect(Fragment* f, n2io::ReferenceEditor* sink, const n2io::ImageFilter* filter) {
    if (f == nullptr || sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return dna3::impl::introspect<TSchema>(f, *sink, filter, dna3::impl::Pass::Whole);
}

template<class TSchema>
inline Result introspect(Fragment* f, n2io::TableEditor* sink, const n2io::ImageFilter* filter) {
    if (f == nullptr || sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return dna3::impl::introspect<TSchema>(f, *sink, filter);
}

}  // namespace ext

}  // namespace dna3
