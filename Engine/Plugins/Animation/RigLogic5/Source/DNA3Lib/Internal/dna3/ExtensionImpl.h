// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Schema-extension authoring plumbing: pulls in the wire schema and n2io
// internals, so include it from an extension's .cpp only. The author's
// public header declares a plain interface (typed accessors behind a
// create/destroy factory, the Fragment/DNA idiom) and nothing of dna3's.

// DNA3_EXTENSION_AUTHOR is set by the `DNA3::extension_api` CMake target. The
// author-tier headers check it so an unlinked TU gets a named error here
// instead of an obscure `<n2io/...>: not found` deep in the include chain.
#ifndef DNA3_EXTENSION_AUTHOR
    #error                                                                                                                       \
        "<dna3/ExtensionImpl.h> is for extension AUTHORS only. Link the DNA3::extension_api CMake target to opt in; consumer TUs include the author's public header alone."
#endif

#include "dna3/Backing.h"
#include "dna3/FiltersImpl.h"
#include "dna3/IntrospectImpl.h"
#include "dna3/Schema.h"
#include "dna3/ValidationImpl.h"

#include <n2io/Compact.h>
#include <n2io/Convert.h>
#include <n2io/Filter.h>
#include <n2io/Image.h>
#include <n2io/Insert.h>
#include <n2io/Remap.h>
#include <n2io/Resize.h>
#include <n2io/Schema.h>
#include <n2io/SchemaIntegrity.h>
#include <n2io/TypeList.h>
#include <n2io/Validation.h>

#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

#include <cassert>
#include <cstdint>
#include <type_traits>

namespace dna3 {
namespace ext {

// Whether every unit of the pack `TBaseUnits` is one of the pack `TUnits`.
template<class TUnits, class TBaseUnits>
struct HoldsUnitsOf;

template<class TUnits, class... TBaseUnits>
struct HoldsUnitsOf<TUnits, n2io::TypeList<TBaseUnits...>>
    : std::integral_constant<bool, n2io::impl::AllOf<n2io::impl::Contains<TBaseUnits, TUnits>::value...>::value> {};

// The units of a type TDelta declares, at any version (so a Ready one
// stored at a version it does not declare is the counter gate's
// UnknownUnit), among those `filter` names (null: every one): what an
// extension's gates check, a cold base unit the filter names being the
// base's to refuse.
template<class TDelta>
class OwnUnitsFilter final : public n2io::ImageFilter {
public:
    explicit OwnUnitsFilter(const n2io::ImageFilter* filter) :
        filter_{filter} {
    }

    bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override {
        return declares(unit.type) && (filter_ == nullptr || filter_->isUnitNeeded(unit, context));
    }

    bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override {
        return declares(range.type) && (filter_ == nullptr || filter_->isUnitRangeNeeded(range, context));
    }

private:
    static bool declares(n2io::UnitType type) {
        TypeDetector detector{type, false};
        TDelta::forEachUnit(detector);
        return detector.declared;
    }

    struct TypeDetector {
        n2io::UnitType type;
        bool declared;

        template<class TUnit>
        void operator()() {
            declared = declared || TUnit::type() == type;
        }
    };

    const n2io::ImageFilter* filter_;
};

// An extension's validate over one fragment, the tiers selected and no
// other. Header, IndexTable and Hash are the base's own gates, asked of
// the fragment first, over the units `filter` names; UnitLayout, Padding
// and OrdinalCounters run over the extension's DELTA and the fragment's
// own partition (a shared aggregate backing holds the siblings too), the
// units checked its own among those `filter` names.
template<class TDelta>
Result validate(const Fragment& fragment, ValidationTier tiers, const n2io::ImageFilter* filter = nullptr) {
    const auto base = tiers & (ValidationTier::Header | ValidationTier::IndexTable | ValidationTier::Hash);
    if (base != ValidationTier::None) {
        const auto gated = fragment.validate(base, filter);
        if (!gated) {
            return gated;
        }
    }
    if (!any(tiers, ValidationTier::UnitLayout | ValidationTier::OrdinalCounters | ValidationTier::Padding)) {
        return Result{Status::Ok, 0u};
    }
    const n2io::ResidentImage* image = ext::image(&fragment);
    const impl::FragmentScope scoped{fragment, filter};
    if (scoped.answersUnheld(fragment)) {
        return Result{Status::UnitNotResident, 0u};
    }
    const OwnUnitsFilter<TDelta> own{scoped.scope()};
    const auto entries = n2io::validation::partitionOf(fragment.assetId(), fragment.fragmentId(), &own);
    if (!impl::holdsReadyUnits(image, entries)) {
        return Result{Status::UnitNotResident, 0u};
    }
    if (any(tiers, ValidationTier::UnitLayout) && !n2io::validation::isValidUnitLayout<TDelta>(image, entries)) {
        return Result{Status::CorruptUnit, 0u};
    }
    if (any(tiers, ValidationTier::Padding) && !n2io::validation::isValidPadding<TDelta>(image, entries)) {
        return Result{Status::PaddingNotZero, 0u};
    }
    if (any(tiers, ValidationTier::OrdinalCounters)) {
        const auto status = impl::validateOrdinalCounters<TDelta>(image, fragment.assetId(), fragment.fragmentId(), &own);
        if (status != Status::Ok) {
            return Result{status, 0u};
        }
    }
    return Result{Status::Ok, 0u};
}

// Per-extension Fragment plumbing; authors derive a file-local impl in their
// .cpp. TSchema is the full ExtendedSchema, TInterface the author's
// consumer-facing interface (typed accessors behind a virtual destructor),
// TBaseSchema the parent the delta is computed against (DNASchema, or
// another extension's schema when nested).
//
// Constructing the wrapper attaches it (`Backing::attach`, materialising a
// never-backed shell's image): it stands on the dispatcher of its delta
// the fragment carries, or installs one, and its destructor detaches it,
// so a wrapper dies before its fragment and a fragment destroyed under one
// is a defect. The dispatcher's edit hooks and per-extension operations
// all run through `n2io::DeltaSchema<TSchema, TBaseSchema>`: the parent's
// units are the parent's dispatcher's (the storage schema's own answers a
// base unit ahead of the chain; a nested extension's parent wrapper
// answers its own), so an edit of a unit the delta does not declare falls
// through this dispatcher and the wrapper's instantiation cost follows the
// units its schema adds. The wrapper never caches the fragment's image: a
// load may replace the backing under it.
template<class TSchema, class TInterface, class TBaseSchema>
class FragmentExtensionImpl : public TInterface {
    static_assert(std::has_virtual_destructor<TInterface>::value, "TInterface must be an interface with a virtual destructor");

    using TDelta = n2io::DeltaSchema<TSchema, TBaseSchema>;

    // TDelta drops a unit of TSchema by its coordinate: another type at a
    // base unit's (type, version) would leave it unseen and read the base
    // unit under a foreign layout.
    static_assert(HoldsUnitsOf<typename TSchema::Units, typename TBaseSchema::Units>::value,
                  "an extension's schema holds every unit of its base schema");

    // A unit type TBaseSchema declares is TBaseSchema's at every version:
    // its gates check a unit of the type by its own declarations, and no
    // convert step crosses the layers.
    static_assert(n2io::HasNoSharedUnitTypes<typename TBaseSchema::Units, typename TDelta::Units>::value,
                  "an extension adds unit types; a later version of a base unit type is the base schema's to declare");

    // Named so the closures' guard on TSchema stands at the attach as well.
    using ClosureUnits = typename impl::ChunkSchema<TSchema>::Units;

public:
    FragmentExtensionImpl(Fragment* base, MemoryResource* memRes) :
        base_{base},
        memRes_{memRes},
        dispatch_{attach(base)} {
    }

    ~FragmentExtensionImpl() override {
        Backing::detach(base_, dispatch_);
    }

    FragmentExtensionImpl(const FragmentExtensionImpl&) = delete;
    FragmentExtensionImpl& operator=(const FragmentExtensionImpl&) = delete;
    FragmentExtensionImpl(FragmentExtensionImpl&&) = delete;
    FragmentExtensionImpl& operator=(FragmentExtensionImpl&&) = delete;

    // Public so the author's static `destroy(const TInterface*)` can recover
    // the allocator from a downcast without a trampoline (author tier only).
    MemoryResource* memRes() const {
        return memRes_;
    }

protected:
    Fragment* base() {
        return base_;
    }

    const Fragment* base() const {
        return base_;
    }

private:
    // The dispatcher of the delta: the engine's edit hooks and the
    // per-extension operations, acting on `base_`.
    class Dispatch final : public n2io::SchemaDispatchFor<TDelta, ExtensionDispatch> {
    public:
        Dispatch(Fragment* base, MemoryResource* memRes) :
            base_{base},
            memRes_{memRes} {
        }

        ExtensionDispatch::Owned over(Fragment* subject, MemoryResource* memRes) const override {
            return ExtensionDispatch::Owned{pma::PolyAllocator<Dispatch>{memRes}.newObject(subject, memRes),
                                            PolyAllocatorDynamicDestroy<ExtensionDispatch>::bound<Dispatch>(memRes)};
        }

        Result validate(ValidationTier tiers, const n2io::ImageFilter* filter) const override {
            return ext::validate<TDelta>(*base_, tiers, filter);
        }

        // The fragment's own Mutable gates refuse conversion and remap
        // before an extension is driven; compact is driven on every backing
        // and answers the no-op a non-Mutable one gets from the base.
        Result convert(FileVersion targetVersion) override {
            const auto raw = static_cast<n2io::VersionType>(targetVersion);
            return Result{ext::convertStatusOf(n2io::convert<TDelta>(ext::image(base_), raw).status), 0u};
        }

        Result remap(n2io::DatabaseId oldDatabaseId,
                     n2io::AssetId oldAssetId,
                     n2io::FragmentId oldFragmentId,
                     n2io::DatabaseId newDatabaseId,
                     n2io::AssetId newAssetId,
                     n2io::FragmentId newFragmentId) override {
            auto* image = ext::image(base_);
            // The base pass retagged the partition's entries to the new pair
            // and stamped the caches; this extension's ids still carry the
            // old triple. One already carrying the target would be
            // indistinguishable once retagged, so the extension refuses ahead
            // of its rewrite and the fragment restores the image.
            if (oldDatabaseId != newDatabaseId || oldAssetId != newAssetId || oldFragmentId != newFragmentId) {
                const auto carry = impl::validateIdentityCarry<TDelta>(image,
                                                                       newAssetId,
                                                                       newFragmentId,
                                                                       newDatabaseId,
                                                                       newAssetId,
                                                                       newFragmentId);
                if (carry != Status::Ok) {
                    return Result{carry, 0u};
                }
            }
            // Explicit-old n2io::remap form: the base pass has already stamped
            // the image's identity caches to the new triple, so the
            // cache-derived form would no-op. data reports the restamped id
            // elements.
            const auto remapped = n2io::remap<TDelta>(image,
                                                      oldDatabaseId,
                                                      oldAssetId,
                                                      oldFragmentId,
                                                      newDatabaseId,
                                                      newAssetId,
                                                      newFragmentId,
                                                      pma::PolyAllocator<char>{memRes_});
            if (remapped.status != n2io::RemapStatus::Remapped) {
                return Result{Status::RemapFailed, 0u};
            }
            return Result{Status::Ok, remapped.rewritten};
        }

        Result compact() override {
            auto* image = ext::image(base_);
            if ((image->traits() & n2io::traits::Mutable) == 0u) {
                return Result{Status::Ok, 0u};
            }
            const auto reclaimed = n2io::compact<TDelta>(image, pma::PolyAllocator<char>{memRes_}).reclaimed;
            return Result{Status::Ok, reclaimed};
        }

        Result introspect(n2io::FieldVisitor* sink, const n2io::ImageFilter* filter) override {
            return impl::introspect<TDelta>(*base_, *sink, filter, impl::Pass::Delta);
        }

        Result introspect(n2io::ReferenceVisitor* sink, const n2io::ImageFilter* filter) override {
            return impl::introspect<TDelta>(*base_, *sink, filter, impl::Pass::Delta);
        }

        Result introspect(n2io::TableVisitor* sink, const n2io::ImageFilter* filter) override {
            return impl::introspect<TDelta>(*base_, *sink, filter, impl::Pass::Delta);
        }

        Result introspect(n2io::ReferenceEditor* sink, const n2io::ImageFilter* filter) override {
            return impl::introspect<TDelta>(base_, *sink, filter, impl::Pass::Delta);
        }

        Result introspect(n2io::TableEditor* sink, const n2io::ImageFilter* filter) override {
            return impl::introspect<TDelta>(base_, *sink, filter);
        }

        Result introspect(n2io::SchemaVisitor* sink, const n2io::ImageFilter* filter) const override {
            const Fragment* partition = base_;
            return impl::introspect<TDelta>(*sink, impl::SchemaScope{filter, &partition, 1u});
        }

        // From TDelta's unit records at compile time, no field visited: the
        // walk above hands those records and no refusal.
        Result declarations(UnitDeclarations* unitDeclarations) const override {
            if (unitDeclarations == nullptr) {
                return Result{Status::NullArgument, 0u};
            }
            impl::foldUnitRecords<TDelta>(unitDeclarations);
            return Result{};
        }

    private:
        Fragment* base_;
        MemoryResource* memRes_;
    };

    // The prototype hands the fragment its dispatcher through `over`, on
    // the fragment's resource: the dispatcher may outlive this wrapper
    // under a later one.
    static const ExtensionDispatch* attach(Fragment* subject) {
        assert(subject != nullptr && "a wrapper wraps a fragment");
        const Dispatch prototype{subject, nullptr};
        const ExtensionDispatch* standing = Backing::attach(subject, &prototype);
        assert(standing != nullptr && "the delta's dispatcher hands one over every subject");
        return standing;
    }

    Fragment* base_;
    MemoryResource* memRes_;
    const ExtensionDispatch* dispatch_;
};

// Schema-aware mirrors of the public dna3 filters, sharing their engine so
// extension and base selection semantics cannot drift.
template<class TSchema>
using WithDependenciesFilter = impl::WithDependenciesFilter<TSchema>;

template<class TSchema>
using LODFilter = impl::LODFilter<TSchema>;

}  // namespace ext
}  // namespace dna3
