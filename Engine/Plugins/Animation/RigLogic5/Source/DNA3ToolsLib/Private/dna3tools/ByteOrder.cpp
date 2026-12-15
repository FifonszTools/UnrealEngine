// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <dna3tools/ByteOrder.h>

#include "dna3tools/FormatGate.h"
#include "dna3tools/FormatSchema.h"

#include <dna3/ByteOrder.h>
#include <dna3/ByteOrderImpl.h>
#include <dna3/Schema.h>
#include <dna3/Types.h>

#include <n2io/StreamTraits.h>

#include <arrayview/ArrayView.h>

#include <pma/ScopedPtr.h>
#include <pma/TypeDefs.h>

#include <trio/streams/MemoryStream.h>

namespace dna3tools {

dna3::Result swapDNA3ByteOrder(av::ConstArrayView<char> bytes, dna3::BoundedIOStream* output, pma::MemoryResource* memRes) {
    if (output == nullptr) {
        return dna3::Result{dna3::Status::NullArgument, 0u};
    }
    const dna3::ByteOrder order = dna3::detectByteOrder(bytes);
    // The one copy, aligned for the image header: judged on the side in this
    // host's byte order, swapped in place and written.
    pma::Vector<char, dna3::format::ImageAllocator> image{bytes.begin(), bytes.end(), dna3::format::ImageAllocator{memRes}};
    const av::ArrayView<char> view{image.data(), image.size()};
    if (order == dna3::ByteOrder::Native && !formatUnitsGated(av::ConstArrayView<char>{image.data(), image.size()}, memRes)) {
        return dna3::Result{dna3::Status::CorruptUnit, 0u};
    }
    const dna3::Result swapped = dna3::ext::swapByteOrder<FormatUnitsSchema>(view);
    if (!swapped) {
        return swapped;
    }
    if (order == dna3::ByteOrder::Foreign && !formatUnitsGated(av::ConstArrayView<char>{image.data(), image.size()}, memRes)) {
        return dna3::Result{dna3::Status::CorruptUnit, 0u};
    }
    if (!n2io::StreamTraits<dna3::BoundedIOStream>::write(*output, image.data(), image.size())) {
        return dna3::Result{dna3::Status::SaveFailed, 0u};
    }
    return swapped;
}

pma::ScopedPtr<trio::MemoryStream> swapDNA3ByteOrder(av::ConstArrayView<char> bytes, pma::MemoryResource* memRes) {
    auto stream = pma::makeScoped<trio::MemoryStream>(memRes);
    stream->open();
    if (!swapDNA3ByteOrder(bytes, stream.get(), memRes)) {
        return {};
    }
    stream->seek(0);
    return stream;
}

}  // namespace dna3tools
