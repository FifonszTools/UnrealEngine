// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#ifndef DNA3_EXTENSION_AUTHOR
    #error "<dna3/Backing.h> is for extension AUTHORS only. Link the DNA3::extension_api CMake target to opt in."
#endif

#include "dna3/Defs.h"
#include "dna3/Fragment.h"
#include "dna3/Types.h"

#include <n2io/Convert.h>
#include <n2io/Image.h>
#include <n2io/Introspect.h>
#include <n2io/Manifest.h>
#include <n2io/TypeDefs.h>
#include <n2io/Types.h>

namespace dna3 {

struct UnitDeclarations;

namespace impl {

// The residency of `idx`, an entry of `image`'s IndexTable `indexTable`,
// through the image's own read: a streaming image answers under its lock,
// where a read completing on another thread writes the entry.
inline n2io::UnitStatus residencyOf(const n2io::ResidentImage* image,
                                    const n2io::IndexTable* indexTable,
                                    const n2io::Index& idx) {
    return image->status(static_cast<n2io::LengthType>(&idx - indexTable->indices.data()));
}

}  // namespace impl

namespace ext {

class ExtensionDispatch;

// The extension author tier's one door into a fragment's private state, so
// that the public Fragment stays identical in every TU and consumers never
// see the storage layer; a member belongs here only when it needs state of
// Fragment::Impl that no author-tier type may hold.
struct DNA3API_TYPE Backing {
    // A dispatcher reaches the image's chain through `attach`; one installed
    // on the image by hand is an `ExtensionDispatch`, as the fragment's verbs
    // read every dispatcher on the chain as one, unchecked: a plain
    // `n2io::SchemaDispatch` there is undefined behaviour.
    DNA3API_MEMBER static n2io::ResidentImage* image(Fragment* fragment);
    DNA3API_MEMBER static const n2io::ResidentImage* image(const Fragment* fragment);

    // A wrapper's attach: it stands on the dispatcher on `fragment`'s image
    // that declares the same non-empty set of unit types `prototype`
    // declares - whoever installed it: a copy, a view, an earlier wrapper
    // or an author by hand - and where none does, on the one
    // `prototype->over(fragment)` makes, installed: a fragment carries one
    // dispatcher a delta whatever the wrappers over it. A `prototype` whose
    // delta declares no unit type has no dispatcher to find and installs
    // its own. A dispatcher declaring none of those types is another
    // extension's; one declaring some of them and not all, or others beside
    // them, is two schemas claiming one unit type, a defect an assert trips
    // on. A dispatcher a copy carries counts as attached to the copy for the
    // copy's life: two extensions whose deltas share a unit type are never
    // used on one fragment or on its copies. The match walks each dispatcher's unit records
    // against `prototype`'s declarations, allocating nothing. Null where
    // `fragment` or `prototype` is null or `over` hands none. An attach and
    // a detach mutate `fragment`: neither runs beside a const operation on
    // it on another thread.
    DNA3API_MEMBER static ExtensionDispatch* attach(Fragment* fragment, const ExtensionDispatch* prototype);

    // A wrapper's end, `dispatch` the one its attach answered, `fragment`
    // never null: the fragment is left as that attach found it, a
    // dispatcher the attach installed going with the last wrapper standing
    // on it.
    DNA3API_MEMBER static void detach(Fragment* fragment, const ExtensionDispatch* dispatch);
};

inline n2io::ResidentImage* image(Fragment* fragment) {
    return Backing::image(fragment);
}

inline const n2io::ResidentImage* image(const Fragment* fragment) {
    return Backing::image(fragment);
}

// The dispatcher a wrapper stands on, installed on its fragment's image, carrying the
// per-extension operations beside the engine's edit hooks. The installed
// chain is the fragment's registry of attached extensions: the fragment's
// whole-image verbs (and the aggregate's, fragment by fragment) drive the
// operations below in install order, each verb at the point its own
// contract states. Each hook and operation covers the units the
// extension's schema adds over its parent, never the parent's (a nested
// extension's parent covers those through its own dispatcher).
class DNA3API_TYPE ExtensionDispatch : public n2io::SchemaDispatch {
public:
    using Owned = ScopedPtr<ExtensionDispatch, PolyAllocatorDynamicDestroy<ExtensionDispatch>>;

    DNA3API_MEMBER ~ExtensionDispatch() override;

    // This extension over `subject`: a dispatcher of the same schema whose
    // operations act on `subject`, allocated from `memRes` and not yet
    // installed. A copy of a fragment (`Fragment::create` over a source)
    // carries its source's attached extensions through these, and so does
    // the ReadOnly fragment `DNA::create` over a source makes of one that
    // is not Mutable: `subject` may hold a backing no edit reaches.
    virtual Owned over(Fragment* subject, MemoryResource* memRes) const = 0;

    // The payload gates `tiers` selects - UnitLayout, Padding and
    // OrdinalCounters, the only tiers it is handed - over the extension's
    // units among those `filter` names (null: every one). `tiers` is what
    // Fragment::validate was asked, or OrdinalCounters from the stream
    // load: nothing is added.
    // Result{Ok, 0} on success.
    virtual Result validate(ValidationTier tiers, const n2io::ImageFilter* filter) const = 0;

    // Per-Unit conversion through `n2io::UnitConverter` for the
    // extension's Units. Result{Ok, 0} on full success.
    virtual Result convert(FileVersion targetVersion) = 0;

    // Rewrites every `Array<PersistentId>` in the extension's Units. The
    // fragment supplies the OLD identity triple, captured BEFORE the base
    // pass: that pass stamps the shared image's identity caches to the new
    // triple, so a cache-derived "old" would read old == new and silently
    // no-op. Result{Ok, N} (N = ids restamped) or Result{RemapFailed, 0}
    // on a non-Mutable backing.
    virtual Result remap(n2io::DatabaseId oldDatabaseId,
                         n2io::AssetId oldAssetId,
                         n2io::FragmentId oldFragmentId,
                         n2io::DatabaseId newDatabaseId,
                         n2io::AssetId newAssetId,
                         n2io::FragmentId newFragmentId) = 0;

    // Fragment::compact's reclaim for the extension's Units.
    // Result{Ok, bytesReclaimed}; no-op on non-Mutable backings.
    virtual Result compact() = 0;

    // The walks of dna3::introspect over the extension's Units `filter`
    // admits (nullptr: every one), the public overloads' shape without the
    // fragment, driven after the base schema's units with the caller's
    // visitor or editor: the reads deliver the extension's fields, reference
    // cells and tables, the reference edit writes its Nulls in place, the
    // table edit hands the extension's tables out as the base's are.
    // Verdicts as the public forms' - UnitNotResident with the skipped
    // count, the table read's CorruptUnit at a diverged table, an edit's
    // Cancelled with the edits made standing - and a read answers Cancelled
    // when the visitor stopped, the fragment's signal to drive no further
    // extension. A read's UnitNotResident ends no drive, and the count a
    // read answers beside it or beside Cancelled is not read; a read
    // evicts no unit.
    virtual Result introspect(n2io::FieldVisitor* sink, const n2io::ImageFilter* filter) = 0;
    virtual Result introspect(n2io::ReferenceVisitor* sink, const n2io::ImageFilter* filter) = 0;
    virtual Result introspect(n2io::TableVisitor* sink, const n2io::ImageFilter* filter) = 0;
    virtual Result introspect(n2io::ReferenceEditor* sink, const n2io::ImageFilter* filter) = 0;
    virtual Result introspect(n2io::TableEditor* sink, const n2io::ImageFilter* filter) = 0;

    // The schema walk of dna3::introspect over the units the extension's
    // schema adds: their declared trees, no fragment and no values; `sink`
    // is never null. What the fragment asks of an extension - whether it
    // declares a unit, the unit version a file version selects, a unit's
    // label - is a fold of this walk. A label it hands outlives the walk:
    // a static string. A fold of a refused walk holds the records handed
    // before the refusal: a unit of this extension or of one attached
    // after it that none of them names is undeclared to it. `filter` scopes
    // the walk as it scopes dna3::introspect's schema walk (null: every
    // unit); an author's override takes it beside `sink`.
    virtual Result introspect(n2io::SchemaVisitor* sink, const n2io::ImageFilter* filter) const = 0;

    // `unitDeclarations` folded over this dispatcher's `introspect` walk,
    // unscoped: the default runs that walk and answers its verdict. An
    // override answers the same fold and the same verdict: it hands
    // `unitDeclarations` the unit records of `unitDeclarations->type` that
    // walk hands, in its order, and may leave every other event out. An
    // assert build folds the walk beside each fold the fragment asks and
    // trips where the two differ. NullArgument where `unitDeclarations` is
    // null.
    DNA3API_MEMBER virtual Result declarations(UnitDeclarations* unitDeclarations) const;
};

// The engine's convert verdict as the fragment's Status. Its two refusals
// share ConversionFailed: a foreign partition's convertible entry is a shape
// no public load produces (one Mutable image per partition), so a caller
// could never observe a verdict of its own.
inline Status convertStatusOf(n2io::ConvertStatus verdict) {
    return verdict == n2io::ConvertStatus::Converted ? Status::Ok : Status::ConversionFailed;
}

}  // namespace ext
}  // namespace dna3
