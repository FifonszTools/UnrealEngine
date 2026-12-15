// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Introspect.h"
#include "dna3/IntrospectImpl.h"

#include "dna3/DNA.h"
#include "dna3/FragmentImpl.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"

#include <cassert>
#include <cstddef>

namespace dna3 {

static_assert(n2io::PathSubscriptsOf<format::DNASchema>::kCapacity == kSubscriptDepth,
              "kSubscriptDepth is the DNA3 schema's deepest subscript chain");

PathSubscripts subscriptsOf(const n2io::PathComponent* path) {
    return n2io::subscriptsOf<format::DNASchema>(path);
}

Result introspect(const Fragment& f, n2io::ReferenceVisitor* sink, const n2io::ImageFilter* filter) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return impl::asRead(readThroughExtensions(f, *sink, filter, &impl::introspect<format::DNASchema>, impl::Pass::Base));
}

Result introspect(const DNA& dna, n2io::ReferenceVisitor* sink, const n2io::ImageFilter* filter) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return impl::asRead(readAcrossFragments(dna, *sink, filter, &impl::introspect<format::DNASchema>, impl::Pass::Base));
}

Result introspect(Fragment* f, n2io::ReferenceEditor* sink, const n2io::ImageFilter* filter) {
    if (f == nullptr || sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const Result base = impl::introspect<format::DNASchema>(f, *sink, filter, impl::Pass::Base);
    if (!base) {
        return base;
    }
    n2io::SizeType nulled = base.data;
    const Result driven = driveExtensions(ext::image(f), [sink, filter, &nulled](ext::ExtensionDispatch& extension) {
        const Result result = extension.introspect(sink, filter);
        nulled += result.data;
        return result;
    });
    return driven.status == Status::Ok || driven.status == Status::Cancelled ? Result{driven.status, nulled} : driven;
}

Result introspect(DNA* dna, n2io::ReferenceEditor* sink, const n2io::ImageFilter* filter) {
    if (dna == nullptr || sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const auto fragments = dna->fragments();
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        n2io::ResidentImage* image = nullptr;
        const Result gate = impl::requireMutable(fragments[i], image);
        if (!gate) {
            return gate;
        }
        if (impl::FragmentScope{*fragments[i], filter}.answersUnheld(*fragments[i])) {
            return Result{Status::UnitNotResident, 0u};
        }
        const auto undeclared = impl::undeclaredUnits<format::DNASchema>(*fragments[i], filter, impl::Pass::Base);
        if (undeclared.numRefused != 0u) {
            return Result{Status::UnknownUnit, undeclared.numRefused};
        }
    }
    n2io::SizeType nulled = 0u;
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        const Result one = introspect(fragments[i], sink, filter);
        nulled += one.data;
        if (!one) {
            return Result{one.status, nulled};
        }
    }
    return Result{Status::Ok, nulled};
}

}  // namespace dna3
