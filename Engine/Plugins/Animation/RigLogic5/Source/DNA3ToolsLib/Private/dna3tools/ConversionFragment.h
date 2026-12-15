// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "dna3tools/FileBytes.h"
#include "dna3tools/Ids.h"
#include <dna3tools/FormatExtension.h>

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/types/Aliases.h>

#include <arrayview/ArrayView.h>

#include <pma/MemoryResource.h>
#include <pma/ScopedPtr.h>

#include <trio/streams/MemoryStream.h>

#include <n2io/Macros.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

// A fragment under the conversion extension for as long as it is read or
// written: the extension ends ahead of its fragment. A function holding one
// hands back an empty one by name, `ConversionFragment{}`: behind
// `return {}` msvc-v140 leaves the held one's extension on its resource.
struct ConversionFragment {
    dna3::ScopedPtr<dna3::Fragment> fragment;
    FormatExtensionPtr extension;
};

// `fragment` under the conversion extension, attached on `memRes`. No
// extension for no fragment.
inline ConversionFragment makeConversionFragment(dna3::ScopedPtr<dna3::Fragment> fragment, pma::MemoryResource* memRes) {
    ConversionFragment held;
    held.fragment = std::move(fragment);
    if (held.fragment) {
        held.extension = FormatExtensionPtr{FormatExtension::create(held.fragment.get(), memRes)};
    }
    return held;
}

// An empty fragment on `memRes` under the conversion extension, for an
// import to author into. No fragment where none can be made.
inline ConversionFragment makeEmptyConversionFragment(pma::MemoryResource* memRes) {
    return makeConversionFragment(makeEmptyFragment(memRes), memRes);
}

// A loader's verdict: the gate that refused and its answer - the load's
// under Load, validate(Structural)'s under Structural. Of the fragment
// handed out it is the load's answer: Ok, or the NewerFileVersion
// noteNewerFileVersion states. As constructed it is the verdict where no
// fragment can be made.
struct LoadVerdict {
    enum class Gate {
        Load,
        Structural
    };

    Gate gate = Gate::Load;
    dna3::Result result{dna3::Status::LoadFailed, 0u};
};

namespace impl {

// The loaders' one body: `load` is the load step over the fresh shell,
// writing the load's answer and true where its loader takes that answer.
template<typename TLoad>
ConversionFragment gatedConversionFragment(TLoad load, LoadVerdict* verdict, pma::MemoryResource* memRes) {
    if (verdict == nullptr) {
        return ConversionFragment{};
    }
    *verdict = LoadVerdict{};
    ConversionFragment held = makeConversionFragment(dna3::makeScoped<dna3::Fragment>(memRes), memRes);
    if (!held.fragment || !load(held.fragment.get(), &verdict->result)) {
        return ConversionFragment{};
    }
    const dna3::Result gated = held.fragment->validate(dna3::ValidationTier::Structural);
    if (!gated) {
        verdict->gate = LoadVerdict::Gate::Structural;
        verdict->result = gated;
        return ConversionFragment{};
    }
    return held;
}

}  // namespace impl

// `dna3Bytes` loaded as one fragment on `memRes`, the conversion extension
// attached ahead of the load, and handed out gated for typed reads: past the
// load's Ok and the structural gate, which judges the recorded orders too
// through the extension and without which a crafted image drives reads out
// of bounds. No fragment on a refusal, `*verdict` naming it for the caller to
// word, and none for a null `verdict`. The image is copied: the backing is
// Mutable, and the load's ordinal-counter gate judges the extension's tables
// beside the base's. An image above FileVersion::latest is a refusal - the
// load's NewerFileVersion, or its UnknownUnit where the image holds a unit
// version this build does not declare: the fragment is one to write back,
// and this build writes no unit it does not type.
inline ConversionFragment loadDNA3Fragment(av::ConstArrayView<char> dna3Bytes,
                                           LoadVerdict* verdict,
                                           pma::MemoryResource* memRes) {
    return impl::gatedConversionFragment(
        [dna3Bytes, memRes](dna3::Fragment* fragment, dna3::Result* loaded) -> bool {
            const auto stream = pma::makeScoped<trio::MemoryStream>(memRes);
            if ((dna3Bytes.size() != 0u) && !transferred(stream->write(dna3Bytes.data(), dna3Bytes.size()), dna3Bytes.size())) {
                return false;
            }
            stream->seek(0u);
            *loaded = fragment->load(stream.get());
            return static_cast<bool>(*loaded);
        },
        verdict,
        memRes);
}

// loadDNA3Fragment over the bytes where they stand, for a caller that only
// reads: `dna3Bytes` outlive the fragment; bytes not aligned as an image
// header is are a load refusal; the backing is not Mutable, and no
// ordinal-counter gate runs. An image above FileVersion::latest is handed
// out as stored, under the load's NewerFileVersion.
inline ConversionFragment loadDNA3FragmentInPlace(av::ConstArrayView<char> dna3Bytes,
                                                  LoadVerdict* verdict,
                                                  pma::MemoryResource* memRes) {
    return impl::gatedConversionFragment(
        [dna3Bytes](dna3::Fragment* fragment, dna3::Result* loaded) -> bool {
            *loaded = fragment->load(dna3Bytes.data(), dna3Bytes.size());
            return loaded->supported();
        },
        verdict,
        memRes);
}

}  // namespace dna3tools
