// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Backing.h"

#include "dna3/FragmentImpl.h"
#include "dna3/Introspect.h"

#include <n2io/Image.h>
#include <n2io/Introspect.h>
#include <n2io/UnitMetadata.h>

#include <cassert>
#include <cstddef>
#include <utility>

namespace dna3 {
namespace ext {

namespace {

// The unit records a schema walk hands, each asked of `other`'s
// declarations: whether `other` declares its unit type.
class UnitTypesSharedWith final : public n2io::SchemaVisitor {
public:
    explicit UnitTypesSharedWith(const ExtensionDispatch* other_) :
        other{other_},
        shared{0u},
        unshared{0u} {
    }

    void onUnitBegin(const n2io::UnitMetadata& metadata) override {
        UnitDeclarations declarations{metadata.type, metadata.version, FileVersion::latest};
        const Result folded = other->declarations(&declarations);
        if (folded && declarations.typeDeclared) {
            ++shared;
        } else {
            ++unshared;
        }
    }

    const ExtensionDispatch* other;
    std::size_t shared;
    std::size_t unshared;
};

// Whether `candidate` is the dispatcher of `prototype`'s delta: the two
// declare one set of unit types.
bool declaresTheUnitTypesOf(const ExtensionDispatch& candidate, const ExtensionDispatch& prototype) {
    UnitTypesSharedWith candidateRecords{&prototype};
    if (!candidate.introspect(&candidateRecords, nullptr) || candidateRecords.shared == 0u) {
        return false;
    }
    UnitTypesSharedWith prototypeRecords{&candidate};
    const bool walked = static_cast<bool>(prototype.introspect(&prototypeRecords, nullptr));
    const bool same = walked && candidateRecords.unshared == 0u && prototypeRecords.unshared == 0u;
    // Asserts off, the attach installs a second dispatcher: an edit hook of a shared unit is answered by the first
    // dispatcher on the chain and never by both, and the whole-image operations walk that unit once a dispatcher.
    assert(same && "two extensions' schemas declare one unit type");
    return same;
}

// The dispatcher on an image of `prototype`'s delta, null where none is.
class DispatcherOfDelta final : public n2io::SchemaDispatchSink {
public:
    explicit DispatcherOfDelta(const ExtensionDispatch* prototype_) :
        prototype{prototype_},
        found{nullptr} {
    }

    bool visit(n2io::SchemaDispatch* dispatch) override {
        ExtensionDispatch& candidate = extensionOf(*dispatch);
        if (!declaresTheUnitTypesOf(candidate, *prototype)) {
            return true;
        }
        found = &candidate;
        return false;
    }

    const ExtensionDispatch* prototype;
    ExtensionDispatch* found;
};

// Whether `wanted` is on an image's chain.
class InstalledDispatch final : public n2io::SchemaDispatchSink {
public:
    explicit InstalledDispatch(const ExtensionDispatch* wanted_) :
        wanted{wanted_},
        installed{false} {
    }

    bool visit(n2io::SchemaDispatch* dispatch) override {
        installed = &extensionOf(*dispatch) == wanted;
        return !installed;
    }

    const ExtensionDispatch* wanted;
    bool installed;
};

}  // namespace

ExtensionDispatch::~ExtensionDispatch() = default;

Result ExtensionDispatch::declarations(UnitDeclarations* unitDeclarations) const {
    if (unitDeclarations == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return introspect(unitDeclarations, nullptr);
}

ExtensionDispatch* Backing::attach(Fragment* fragment, const ExtensionDispatch* prototype) {
    if (fragment == nullptr || prototype == nullptr) {
        return nullptr;
    }
    Fragment::Impl& impl = *fragment->pImpl;
    DispatcherOfDelta standing{prototype};
    impl.image()->enumerateSchemaDispatches(&standing);
    if (standing.found != nullptr) {
        for (auto& own : impl.attached) {
            if (own.dispatch.get() == standing.found) {
                ++own.wrappers;
            }
        }
        return standing.found;
    }
    auto owned = prototype->over(fragment, impl.memRes);
    if (!owned) {
        return nullptr;
    }
    impl.image()->installSchemaDispatch(owned.get());
    impl.attached.push_back(Fragment::Impl::Attachment{std::move(owned), 1u, false});
    return impl.attached.back().dispatch.get();
}

void Backing::detach(Fragment* fragment, const ExtensionDispatch* dispatch) {
    assert(fragment != nullptr && "a wrapper detaches from the fragment it wraps");
    Fragment::Impl& impl = *fragment->pImpl;
    auto own = impl.attached.begin();
    while (own != impl.attached.end() && own->dispatch.get() != dispatch) {
        ++own;
    }
    // One no attachment holds, on the chain, was installed by hand: its
    // installer ends it. One on neither is a wrapper's second end.
    if (own == impl.attached.end()) {
        InstalledDispatch byHand{dispatch};
        impl.image()->enumerateSchemaDispatches(&byHand);
        assert(byHand.installed && "a wrapper detached from a dispatcher the fragment does not hold");
        return;
    }
    assert(own->wrappers != 0u && "a wrapper detached from a dispatcher it does not stand on");
    --own->wrappers;
    if (own->wrappers == 0u && !own->carried) {
        impl.image()->uninstallSchemaDispatch(own->dispatch.get());
        impl.attached.erase(own);
    }
}

}  // namespace ext
}  // namespace dna3
