// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Introspect.h"
#include "dna3/IntrospectImpl.h"

#include "dna3/DNA.h"
#include "dna3/FragmentImpl.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"

#include <cstddef>

namespace dna3 {

// Thin delegation to the same impl::introspect set extension authors reach
// through dna3::ext::introspect<TSchema>, so base and extension walks
// cannot drift. One TU per capability (field/table here, references and
// schema in their own TUs) keeps each object under the MSVC per-object
// section limit in unoptimized builds.

Result introspect(const Fragment& f, n2io::FieldVisitor* sink, const n2io::ImageFilter* filter) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return impl::asRead(readThroughExtensions(f, *sink, filter, &impl::introspect<format::DNASchema>, impl::Pass::Base));
}

Result introspect(const DNA& dna, n2io::FieldVisitor* sink, const n2io::ImageFilter* filter) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return impl::asRead(readAcrossFragments(dna, *sink, filter, &impl::introspect<format::DNASchema>, impl::Pass::Base));
}

Result introspect(const Fragment& f, n2io::TableVisitor* sink, const n2io::ImageFilter* filter) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return impl::asRead(readThroughExtensions(f, *sink, filter, &impl::introspect<format::DNASchema>, impl::Pass::Base));
}

Result introspect(const DNA& dna, n2io::TableVisitor* sink, const n2io::ImageFilter* filter) {
    if (sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    return impl::asRead(readAcrossFragments(dna, *sink, filter, &impl::introspect<format::DNASchema>, impl::Pass::Base));
}

Result introspect(Fragment* f, n2io::TableEditor* sink, const n2io::ImageFilter* filter) {
    if (f == nullptr || sink == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const auto base = impl::introspect<format::DNASchema>(f, *sink, filter);
    if (!base) {
        return base;
    }
    return driveExtensions(ext::image(f),
                           [sink, filter](ext::ExtensionDispatch& extension) { return extension.introspect(sink, filter); });
}

Result introspect(DNA* dna, n2io::TableEditor* sink, const n2io::ImageFilter* filter) {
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
    }
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        const Result one = introspect(fragments[i], sink, filter);
        if (!one) {
            return one;
        }
    }
    return Result{};
}

}  // namespace dna3
