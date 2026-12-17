// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Introspect.h"
#include "dna3/IntrospectImpl.h"

#include "dna3/Backing.h"
#include "dna3/DNA.h"
#include "dna3/FragmentImpl.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"

#include <n2io/Image.h>
#include <n2io/Manifest.h>
#include <n2io/Schema.h>
#include <n2io/SchemaFingerprint.h>
#include <n2io/TypeDefs.h>

#include <arrayview/ArrayView.h>

#include <cassert>
#include <cstddef>
#include <cstring>

namespace dna3 {

Result introspect(n2io::UnitType type, n2io::VersionType version, n2io::SchemaVisitor* sink) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return impl::introspect<format::DNASchema>(type, version, *sink);
}

Result introspect(n2io::SchemaVisitor* sink) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return impl::introspect<format::DNASchema>(*sink);
}

namespace {

const n2io::IndexTable* indexTableOf(const Fragment& f) {
    return n2io::indexTableOf(static_cast<const n2io::Image*>(ext::image(&f)));
}

// Whether the fragment's own index entries hold a unit of (type, version).
bool holdsPair(const Fragment& f, n2io::UnitType type, n2io::VersionType version) {
    const n2io::IndexTable* indexTable = indexTableOf(f);
    if (indexTable == nullptr) {
        return false;
    }
    const n2io::AssetId assetId = f.assetId();
    const n2io::FragmentId fragmentId = f.fragmentId();
    const n2io::LengthType slot = indexTable->position(type, version, 0u, assetId, fragmentId);
    if (slot == indexTable->indices.length()) {
        return false;
    }
    const n2io::Index& idx = indexTable->indices.data()[slot];
    return idx.type == type && idx.version == version && idx.assetId == assetId && idx.fragmentId == fragmentId;
}

bool heldByAny(av::ConstArrayView<const Fragment* const> fragments, n2io::UnitType type, n2io::VersionType version) {
    for (const Fragment* fragment : fragments) {
        if (holdsPair(*fragment, type, version)) {
            return true;
        }
    }
    return false;
}

// Each (type, version) pair of `f`'s own index entries that no fragment of
// `earlier` holds, walked once into `sink`. The table sorts by type, then
// version, so the partition's entries of one pair lie together.
void walkHeldPairs(const Fragment& f, av::ConstArrayView<const Fragment* const> earlier, n2io::SchemaVisitor& sink) {
    const n2io::IndexTable* indexTable = indexTableOf(f);
    if (indexTable == nullptr) {
        return;
    }
    const n2io::AssetId assetId = f.assetId();
    const n2io::FragmentId fragmentId = f.fragmentId();
    const n2io::Index* previous = nullptr;
    const n2io::LengthType numEntries = indexTable->indices.length();
    for (n2io::LengthType slot = 0u; slot < numEntries; ++slot) {
        const n2io::Index& idx = indexTable->indices.data()[slot];
        if (idx.assetId != assetId || idx.fragmentId != fragmentId) {
            continue;
        }
        const bool nextPair = previous == nullptr || idx.type != previous->type || idx.version != previous->version;
        previous = &idx;
        if (nextPair && !heldByAny(earlier, idx.type, idx.version)) {
            // UnknownUnit for a pair the base schema does not declare, whose
            // walk fires no event.
            static_cast<void>(impl::introspect<format::DNASchema>(idx.type, idx.version, sink));
        }
    }
}

}  // namespace

n2io::HashType fingerprint(n2io::walk::FingerprintScope scope) {
    n2io::walk::SchemaFingerprint sink{scope};
    static_cast<void>(impl::introspect<format::DNASchema>(sink));
    return sink.value();
}

n2io::HashType fingerprint(n2io::walk::FingerprintScope scope, const Fragment& fragment) {
    n2io::walk::SchemaFingerprint sink{scope};
    walkHeldPairs(fragment, av::ConstArrayView<const Fragment* const>{}, sink);
    return sink.value();
}

n2io::HashType fingerprint(n2io::walk::FingerprintScope scope, const DNA& dna) {
    n2io::walk::SchemaFingerprint sink{scope};
    const auto fragments = dna.fragments();
    for (std::size_t i = 0u; i < fragments.size(); ++i) {
        walkHeldPairs(*fragments[i], av::ConstArrayView<const Fragment* const>{fragments.data(), i}, sink);
    }
    return sink.value();
}

namespace impl {

Result introspect(const Fragment& frag, n2io::SchemaVisitor& sink, Pass pass, const n2io::ImageFilter* filter) {
    if (pass != Pass::Delta) {
        const Fragment* partition = &frag;
        const Result base = introspect<format::DNASchema>(sink, SchemaScope{filter, &partition, 1u});
        if (pass == Pass::Base || !base) {
            return base;
        }
    }
    return driveExtensions(ext::image(&frag),
                           [&sink, filter](ext::ExtensionDispatch& extension) { return extension.introspect(&sink, filter); });
}

namespace {

#ifndef NDEBUG
// Two folds agree whole, a label by its text: two translation units'
// literals of one label need not share an address.
bool sameFold(const UnitDeclarations& lhs, const UnitDeclarations& rhs) {
    const char* lhsLabel = lhs.declaration.unitLabel;
    const char* rhsLabel = rhs.declaration.unitLabel;
    const bool sameLabel =
        (lhsLabel == nullptr || rhsLabel == nullptr) ? lhsLabel == rhsLabel : std::strcmp(lhsLabel, rhsLabel) == 0;
    return sameLabel && lhs.type == rhs.type && lhs.version == rhs.version && lhs.fileVersion == rhs.fileVersion &&
           lhs.typeDeclared == rhs.typeDeclared && lhs.declared == rhs.declared && lhs.required == rhs.required &&
           lhs.selected == rhs.selected && lhs.entered == rhs.entered && lhs.selectedVersion == rhs.selectedVersion &&
           lhs.declaration.type == rhs.declaration.type && lhs.declaration.version == rhs.declaration.version &&
           lhs.declaration.fileVersion == rhs.declaration.fileVersion && lhs.declaration.flags == rhs.declaration.flags &&
           lhs.declaration.size == rhs.declaration.size && lhs.declaration.alignment == rhs.declaration.alignment;
}
#endif

// The guard on an override of ExtensionDispatch::declarations: its records
// are its walk's, so it folds what the walk Fragment::validate and dna3algo
// read folds; one that folds otherwise, or answers another verdict, is a
// defect.
Result foldOf(ext::ExtensionDispatch& extension, UnitDeclarations* declarations) {
#ifndef NDEBUG
    UnitDeclarations walked{*declarations};
    const Result walk = extension.ExtensionDispatch::declarations(&walked);
#endif
    const Result folded = extension.declarations(declarations);
    assert(folded.status == walk.status && sameFold(*declarations, walked) &&
           "an extension's declarations differ from its walk's");
    return folded;
}

}  // namespace

bool AttachedUnitDeclarations::isAttachedUnitNeeded(const n2io::ImageFilter* filter,
                                                    const n2io::UnitQuery& unit,
                                                    const n2io::FilterContext* context) {
    return filter->isUnitNeeded(
        queryOf<format::DNASchema>(unit.type, unit.version, unit.id, unit.assetId, unit.fragmentId, unit.flags, unit.table),
        context);
}

void AttachedUnitDeclarations::fold(n2io::UnitType unitType, n2io::VersionType unitVersion) {
    UnitDeclarations declarations{unitType, unitVersion, FileVersion::latest};
    N2IO_UNUSED(
        driveExtensions(image, [&declarations](ext::ExtensionDispatch& extension) { return foldOf(extension, &declarations); }));
    folded = true;
    type = unitType;
    version = unitVersion;
    declared = declarations.declared;
    // A type no extension declares is looked up in the base schema, which
    // declares it at other versions alone where it does.
    if (!declarations.typeDeclared) {
        foldUnitRecords<format::DNASchema>(&declarations);
    }
    typeDeclared = declarations.typeDeclared;
    declaration = declarations.declaration;
    // Of another version's declaration n2io clears a forged Derived bit by
    // its flags::Required alone: the type is Required where any walked
    // declaration of it states it, whichever the walk hands last.
    if (!declarations.declared && declarations.required) {
        declaration.flags |= n2io::flags::Required;
    }
}

}  // namespace impl

Result introspect(const Fragment& f, n2io::SchemaVisitor* sink, const n2io::ImageFilter* filter) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return impl::introspect(f, *sink, impl::Pass::Whole, filter);
}

Result introspect(const DNA& dna, n2io::SchemaVisitor* sink, const n2io::ImageFilter* filter) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const auto fragments = dna.fragments();
    const Result base = impl::introspect<format::DNASchema>(*sink, impl::SchemaScope{filter, fragments.data(), fragments.size()});
    if (!base) {
        return base;
    }
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        const Result attached = impl::introspect(*fragments[i], *sink, impl::Pass::Delta, filter);
        if (!attached) {
            return attached;
        }
    }
    return Result{};
}

namespace {

struct UnitLabelCollector {
    const char* label = nullptr;

    template<class TUnit>
    void operator()() {
        label = TUnit::unitLabel();
    }
};

}  // namespace

const char* unitLabel(n2io::UnitType type, n2io::VersionType version) {
    UnitLabelCollector collector;
    return format::DNASchema::forUnit(type, version, collector) ? collector.label : nullptr;
}

}  // namespace dna3
