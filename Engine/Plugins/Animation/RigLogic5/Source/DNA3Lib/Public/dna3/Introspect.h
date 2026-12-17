// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Fragment and DNA bindings of the n2io introspection surface. The vocabulary,
// metadata records and capability-typed visitors live in
// <n2io/Introspect.h>: the visitor TYPE selects the operation, no mode
// flags; an n2io::ImageFilter selects the scope, as it does for load,
// fetch, evict and validate.

#include "dna3/DNA.h"
#include "dna3/Defs.h"
#include "dna3/Fragment.h"
#include "dna3/Types.h"

#include <n2io/Image.h>
#include <n2io/Introspect.h>
#include <n2io/Macros.h>
#include <n2io/Schema.h>
#include <n2io/TypeDefs.h>

namespace dna3 {

// Never auto-fetch, never auto-create. The scope is the fragment's
// resident units `filter` admits, nullptr admitting every one, in
// IndexTable order; the partition ids a filter is handed are the
// fragment's own, and it answers alike each time it is asked about a
// unit. An admitted unit whose payload is not resident is
// skipped, and the walk reports UnitNotResident with `data` = the skipped
// count; an admitted unit the schema does not know walks as a frame with
// no field, cell or table events (a scope tolerates foreign units); a
// filter admitting nothing is Ok with no event. The scope is the base
// schema's admitted units, then each attached extension's (attach order),
// a stop ending the walk across them, the skipped count the fragment's
// whole - the units behind the stop counted too. A null sink is a refused
// call, NullArgument, no events fired. The DNA forms walk the loaded
// fragments in the DNA's order with no fragment framing, `filter` handed
// each fragment's own partition ids, a stop ending the walk across
// fragments and the skipped counts summed over the fragments read.

DNA3API Result introspect(const Fragment& f, n2io::FieldVisitor* sink, const n2io::ImageFilter* filter = nullptr);
DNA3API Result introspect(const DNA& dna, n2io::FieldVisitor* sink, const n2io::ImageFilter* filter = nullptr);

// Reference and table walks: a false-returning sink stops the walk across
// units. The reference walk delivers every DECLARED reference cell with
// its ReferenceTopology through onReference, an Edge cell on to onEdge.
DNA3API Result introspect(const Fragment& f, n2io::ReferenceVisitor* sink, const n2io::ImageFilter* filter = nullptr);
DNA3API Result introspect(const DNA& dna, n2io::ReferenceVisitor* sink, const n2io::ImageFilter* filter = nullptr);

// A reference cell's report coordinates: every subscript on its path,
// outermost first, the two innermost as `index` / `subIndex`. Three is the
// DNA schema's deepest subscript chain (an entry's ragged list). A null
// path has no subscripts.
constexpr n2io::LengthType kSubscriptDepth = 3u;
using PathSubscripts = n2io::PathSubscripts<kSubscriptDepth>;
DNA3API PathSubscripts subscriptsOf(const n2io::PathComponent* path);

// A keyed table whose populated owner-anchor column stands at another
// length than its key - the transit state of a Propagation::Off edit - is
// a diverged table: the table walk hands out its key table (whose
// `references` hand the diverged column as the image holds it), ends
// there and reports CorruptUnit
// with `data` 0 - the units skipped ahead of it go unreported, no
// UnitNotResident - and no later unit, extension or fragment is walked.
DNA3API Result introspect(const Fragment& f, n2io::TableVisitor* sink, const n2io::ImageFilter* filter = nullptr);
DNA3API Result introspect(const DNA& dna, n2io::TableVisitor* sink, const n2io::ImageFilter* filter = nullptr);

// The declared tree of one (type, version) - or of every known unit type
// - with no fragment and no values. Empty arrays and absent pointer
// targets disclose their nested declarations here; a value walk cannot
// descend into them. UnknownUnit when the schema does not know the pair.
DNA3API Result introspect(n2io::UnitType type, n2io::VersionType version, n2io::SchemaVisitor* sink);
DNA3API Result introspect(n2io::SchemaVisitor* sink);

// The schema walk hashed in n2io's fingerprint `scope` over the base
// schema's declarations of the (type, version) pairs the subject selects,
// each pair walked once. No subject selects every pair the base schema
// declares (under Declaration, format::DNASchema::fingerprint() for a
// caller that cannot name the schema); a fragment the pairs its own index
// entries hold, what a host holds under UnitLayout beside the image to
// refuse one whose units were laid out by another build's declarations at
// the same unit versions; a DNA the union of the pairs its loaded
// fragments hold. Neither the walk's order nor how many units hold a pair
// shows. A held pair the base schema does not declare adds nothing: an
// attached extension's unit, a unit no schema knows, and a unit version
// the base schema does not declare of a type it declares, which
// Fragment::validate's file version rule refuses. Allocation-free.
DNA3API n2io::HashType fingerprint(n2io::walk::FingerprintScope scope);
DNA3API n2io::HashType fingerprint(n2io::walk::FingerprintScope scope, const Fragment& fragment);
DNA3API n2io::HashType fingerprint(n2io::walk::FingerprintScope scope, const DNA& dna);

// The declared trees of the schemas a fragment is read under: the base
// schema's units, then those each attached extension adds (attach order);
// an extension's refusal ends the walk with its verdict. The DNA form
// walks the base schema's units once, then each loaded fragment's attached
// extensions' in the DNA's order: an extension attached to two fragments
// hands its units once per fragment. `filter` scopes the walk: a
// declaration (type, version) is walked where the filter needs a unit of
// it at some id of the whole id range [0, kLastUnitId] of the fragment's
// partition - the DNA form's base schema units where it needs one of any
// loaded fragment's - every declaration under nullptr. A filter whose key
// range is one key has that key's declaration walked without asking the
// filter which partition it needs.
DNA3API Result introspect(const Fragment& f, n2io::SchemaVisitor* sink, const n2io::ImageFilter* filter = nullptr);
DNA3API Result introspect(const DNA& dna, n2io::SchemaVisitor* sink, const n2io::ImageFilter* filter = nullptr);

N2IO_IGNORE_WEAK_VTABLES_PUSH

// A visitor of the schema walk, not a query of its own: the walk's unit
// records folded for the unit (`type`, `version`) of a file at
// `fileVersion`. After a walk it holds what the walked schemas declare of
// the unit; handed no walk it holds nothing declared. The base schema's
// own answers bypass the walk: its dispatch detection, its unit-type
// lists, the validation gates' tables, and the unit records the file
// version rule and the attached declarations' fold hand this fold itself.
struct UnitDeclarations final : n2io::SchemaVisitor {
    UnitDeclarations(n2io::UnitType type_, n2io::VersionType version_, FileVersion fileVersion_) :
        type{type_},
        version{version_},
        fileVersion{static_cast<n2io::VersionType>(fileVersion_)},
        typeDeclared{false},
        declared{false},
        required{false},
        selected{false},
        entered{},
        selectedVersion{},
        declaration{} {
    }

    void onUnitBegin(const n2io::UnitMetadata& metadata) override {
        if (metadata.type != type) {
            return;
        }
        typeDeclared = true;
        required = required || (metadata.flags & n2io::flags::Required) != 0u;
        if (metadata.version == version || !declared) {
            declared = metadata.version == version;
            declaration = metadata;
        }
        // Of declarations entering together the first walked is selected.
        if (metadata.fileVersion <= fileVersion && (!selected || metadata.fileVersion > entered)) {
            selected = true;
            entered = metadata.fileVersion;
            selectedVersion = metadata.version;
        }
    }

    // The file version rule over the unit: a file above
    // `FileVersion::latest` is not checked; else a type no walked schema
    // declares keeps it, a declared one stored at the selected unit version
    // alone.
    bool selects() const {
        return fileVersion > static_cast<n2io::VersionType>(FileVersion::latest) || !typeDeclared ||
               (selected && version == selectedVersion);
    }

    n2io::UnitType type;
    n2io::VersionType version;
    n2io::VersionType fileVersion;
    bool typeDeclared;                  // a walked schema declares `type` at some version
    bool declared;                      // ... and at `version`: the unit is not unknown
    bool required;                      // a walked declaration of `type` states n2io::Required
    bool selected;                      // a declaration of `type` enters at or below `fileVersion`
    n2io::VersionType entered;          // the file version the selected declaration enters at
    n2io::VersionType selectedVersion;  // of the declaration entering highest at or below `fileVersion`
    // (type, version)'s declaration when declared, else the type's walked
    // last; value-initialized when neither.
    n2io::UnitMetadata declaration;
};

N2IO_IGNORE_WEAK_VTABLES_POP

// The UnitDef's unitLabel() for (type, version), or nullptr when the pair
// is not recognised. The schema is the registry: consumers keep no label
// catalog.
DNA3API const char* unitLabel(n2io::UnitType type, n2io::VersionType version);

// The edit walks, over the base schema's admitted units, then each attached
// extension's through the extension (attach order) - a mutable backing is
// wholly resident, so no unit is skipped. Both edit in place, as a view
// write does: the ReferenceEditor's Null writes PersistentId{} into the
// cell at once and marks the owning unit Dirty (AllowUnresolved cells are
// never offered), the TableEditor's handles write through, and structural
// edits through those handles are legal (the walk re-resolves per step).
// A stop - the editor's Cancel, a table event's false, the walk's own
// refusal of a diverged table or of a TableEditor visit that moved bytes
// the walk reads on through - ends the walk with Cancelled and the edits
// already made stand; the read walks keep a stop the visitor's own.
// Rollback is a transaction's business (the dna3algo pipeline's), never
// the walk's. Result.data = cells nulled; on refusals `data` carries the
// refusing count. An admitted resident unit neither the base schema nor an
// attached extension declares and that carries no n2io::flags::Derived
// refuses the reference edit with UnknownUnit before any cell is written -
// the scope may hold declared references this build cannot see. Where
// every such unit carries it and the fragment holds one such unit anywhere,
// filter or none, an edit whose scope admits a unit it edits evicts every
// Derived unit of the fragment (Fragment::evict) behind the
// refusals and before the first cell, the one write not in place: a view
// or pointer into the image taken before such a call is not used after it.
// A null fragment
// is NullArgument, as a null sink is; an immutable backing refuses
// ImmutableBacking before any unit is read. The DNA forms weigh every
// loaded fragment's refusals first, so a refusal edits and evicts nothing,
// then edit the fragments in the DNA's order, a stop ending the walk
// across them with the edits made standing and `data` summed.
DNA3API Result introspect(Fragment* f, n2io::ReferenceEditor* sink, const n2io::ImageFilter* filter = nullptr);
DNA3API Result introspect(DNA* dna, n2io::ReferenceEditor* sink, const n2io::ImageFilter* filter = nullptr);
DNA3API Result introspect(Fragment* f, n2io::TableEditor* sink, const n2io::ImageFilter* filter = nullptr);
DNA3API Result introspect(DNA* dna, n2io::TableEditor* sink, const n2io::ImageFilter* filter = nullptr);

// Extension schemas introspect through the author tier
// (`dna3::ext::introspect<TSchema>`); authors expose a concrete function
// from their .cpp, consumers never name the schema.

}  // namespace dna3
