// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// Round-trip verification API: load -> convert -> validate -> convert back ->
// compare, returning a RoundTripReport.

#include <dna3tools/Verify.h>

#include "dna3tools/FormatOrder.h"
#include "dna3tools/GUIToRaw.h"
#include "dna3tools/Ids.h"
#include "dna3tools/ReaderCompareCommon.h"
#include "dna3tools/ReportAccess.h"

#include <dna3tools/Compare.h>
#include <dna3tools/Convert.h>

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Views.h>
#include <dna3/types/Aliases.h>

#include <arrayview/ArrayView.h>

#include <n2io/Macros.h>

#include <dna/BinaryStreamReader.h>
#include <dna/BinaryStreamWriter.h>
#include <dna/Configuration.h>
#include <dna/types/Aliases.h>

#include <rdf/RigDefinitionBinaryStreamReader.h>
#include <rdf/types/Aliases.h>

#include <pma/ScopedPtr.h>

#include <status/Status.h>

#include <trio/streams/MemoryStream.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

namespace {

// Whether `a` and `b` are the same bytes; where they are not,
// `firstByteDiffOffset` takes the first diverging offset (== min size when
// one blob prefixes the other).
bool byteEqual(av::ConstArrayView<char> a, av::ConstArrayView<char> b, std::size_t* firstByteDiffOffset) {
    if (detail::memcmpEq(a, b)) {
        return true;
    }
    const std::size_t minSize = std::min(a.size(), b.size());
    std::size_t i = 0;
    for (; i < minSize; ++i) {
        if (a[i] != b[i]) {
            break;
        }
    }
    *firstByteDiffOffset = i;
    return false;
}

// Copy a stream's whole payload out; only the byte compares need it.
pma::Vector<char> drain(trio::MemoryStream& stream, pma::MemoryResource* memRes) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto size = static_cast<std::size_t>(stream.size());
    N2IO_IGNORE_USELESS_CAST_POP
    pma::Vector<char> bytes(size, char{}, pma::PolyAllocator<char>{memRes});
    stream.seek(0);
    if (size != 0u) {
        stream.read(bytes.data(), size);
    }
    return bytes;
}

// The stream a reader reads `bytes` from.
pma::ScopedPtr<trio::MemoryStream> streamOf(av::ConstArrayView<char> bytes, pma::MemoryResource* memRes) {
    auto stream = pma::makeScoped<trio::MemoryStream>(memRes);
    stream->write(bytes.data(), bytes.size());
    return stream;
}

// The reader of the blob `stream` holds, built from `args` behind the
// stream; null where the read failed: a reader tells a failed read through
// sc::Status alone and answers from whatever it parsed, which nothing here
// compares.
template<class TReader, class... TArgs>
pma::ScopedPtr<TReader> readBlob(trio::MemoryStream* stream, TArgs... args) {
    stream->seek(0);
    auto reader = pma::makeScoped<TReader>(stream, args...);
    reader->read();
    if (!sc::Status::isOk()) {
        return nullptr;
    }
    return reader;
}

// `error`, told on stderr with the message of the read that just failed.
const char* readRefused(const char* verifier, const char* error) {
    std::fprintf(stderr, "%s: %s - %s\n", verifier, error, sc::Status::get().message);
    return error;
}

}  // namespace

RoundTripReport verifyDNARoundTrip(av::ConstArrayView<char> dna,
                                   Report* inputVsRt,
                                   Report* rtVsRt2,
                                   pma::MemoryResource* memRes) {
    Report ownInputVsRt{memRes};
    Report ownRtVsRt2{memRes};
    Report& toRt = inputVsRt != nullptr ? *inputVsRt : ownInputVsRt;
    Report& toRt2 = rtVsRt2 != nullptr ? *rtVsRt2 : ownRtVsRt2;
    RoundTripReport report;
    report.inputSize = dna.size();
    const std::size_t recordedInputVsRt = toRt.length();
    const std::size_t recordedRtVsRt2 = toRt2.length();
    const auto refuse = [&](const char* error) -> RoundTripReport {
        ReportAccess::withdrawFrom(toRt, recordedInputVsRt, Report::Code::ValidationError);
        ReportAccess::withdrawFrom(toRt2, recordedRtVsRt2, Report::Code::ValidationError);
        report.error = error;
        return report;
    };
    const std::size_t heldContent = toRt.numEntries(Report::Type::Content);

    auto fragment = makeEmptyFragment(memRes);
    if (!fragment || !importDNABytes(dna, fragment.get(), &toRt, nullptr, memRes)) {
        return refuse("dna->dna3 conversion failed");
    }
    const auto streamA = streamOf(dna, memRes);
    const auto readerA = readBlob<dna::BinaryStreamReader>(streamA.get(), dna::Configuration{}, memRes);
    if (!readerA) {
        return refuse(readRefused("verifyDNARoundTrip", "input dna read failed"));
    }

    // Structural only: Hash is computed during save, so it is not meaningful on
    // a freshly-authored fragment.
    const auto formatExtension = attachFormatExtension(*fragment, memRes);
    if (!fragment->validate(dna3::ValidationTier::Structural)) {
        return refuse("intermediate dna3::Fragment failed validate(Structural)");
    }

    // The reader consumes the stream the export wrote - no intermediate copy.
    auto roundTripped = pma::makeScoped<trio::MemoryStream>(memRes);
    if (!exportDNAStream(*fragment, roundTripped.get(), &toRt, nullptr, memRes)) {
        return refuse("dna3->dna conversion failed");
    }
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto roundTrippedSize = static_cast<std::size_t>(roundTripped->size());
    N2IO_IGNORE_USELESS_CAST_POP
    report.outputSize = roundTrippedSize;
    const auto readerB = readBlob<dna::BinaryStreamReader>(roundTripped.get(), dna::Configuration{}, memRes);
    if (!readerB) {
        return refuse(readRefused("verifyDNARoundTrip", "round-tripped dna read failed"));
    }

    compareDNAReaders(*readerA, *readerB, &toRt);
    report.structuralMatch = toRt.numEntries(Report::Type::Content) == heldContent;

    const auto roundTrippedBytes = drain(*roundTripped, memRes);
    report.byteEqual = byteEqual(dna, {roundTrippedBytes.data(), roundTrippedBytes.size()}, &report.firstByteDiffOffset);

    // RT -> RT2: DNA canonicalizes the byte layout on export, so the input-vs-RT
    // byte compare above is informational only; RT == RT2 is the determinism gate.
    auto fragment2 = makeEmptyFragment(memRes);
    if (!fragment2 ||
        !importDNABytes({roundTrippedBytes.data(), roundTrippedBytes.size()}, fragment2.get(), &toRt2, nullptr, memRes)) {
        return refuse("dna->dna3 (second pass) failed");
    }
    auto roundTripped2 = pma::makeScoped<trio::MemoryStream>(memRes);
    if (!exportDNAStream(*fragment2, roundTripped2.get(), &toRt2, nullptr, memRes)) {
        return refuse("dna3->dna (second pass) failed");
    }
    const auto roundTrippedBytes2 = drain(*roundTripped2, memRes);
    report.rt2Size = roundTrippedBytes2.size();
    const auto readerC = readBlob<dna::BinaryStreamReader>(roundTripped2.get(), dna::Configuration{}, memRes);
    if (!readerC) {
        return refuse(readRefused("verifyDNARoundTrip", "round-tripped dna (second pass) read failed"));
    }

    report.rtByteStable = byteEqual({roundTrippedBytes.data(), roundTrippedBytes.size()},
                                    {roundTrippedBytes2.data(), roundTrippedBytes2.size()},
                                    &report.rtToRt2FirstByteDiffOffset);
    const std::size_t converted = toRt2.length();
    const std::size_t content = toRt2.numEntries(Report::Type::Content);
    const std::size_t reencoded = toRt2.numEntries(Report::Type::Reencoded);
    compareDNAReaders(*readerB, *readerC, &toRt2);
    const std::size_t compared = toRt2.length() - converted;
    report.rtSemanticStable = toRt2.numEntries(Report::Type::Content) == content;
    report.rtReencodedStable = compared != 0u && toRt2.numEntries(Report::Type::Reencoded) - reencoded == compared;

    report.ok = true;
    return report;
}

RoundTripReport verifyRDFRoundTrip(av::ConstArrayView<char> rdf,
                                   Report* inputVsRt,
                                   Report* rtVsRt2,
                                   pma::MemoryResource* memRes) {
    Report ownInputVsRt{memRes};
    Report ownRtVsRt2{memRes};
    Report& toRt = inputVsRt != nullptr ? *inputVsRt : ownInputVsRt;
    Report& toRt2 = rtVsRt2 != nullptr ? *rtVsRt2 : ownRtVsRt2;
    RoundTripReport report;
    report.inputSize = rdf.size();
    const std::size_t recordedInputVsRt = toRt.length();
    const std::size_t recordedRtVsRt2 = toRt2.length();
    const auto refuse = [&](const char* error) -> RoundTripReport {
        ReportAccess::withdrawFrom(toRt, recordedInputVsRt, Report::Code::ValidationError);
        ReportAccess::withdrawFrom(toRt2, recordedRtVsRt2, Report::Code::ValidationError);
        report.error = error;
        return report;
    };
    const std::size_t heldContent = toRt.numEntries(Report::Type::Content);

    auto fragment = makeEmptyFragment(memRes);
    if (!fragment || !importRDFBytes(rdf, fragment.get(), &toRt, nullptr, memRes)) {
        return refuse("rdf->dna3 conversion failed");
    }
    const auto streamA = streamOf(rdf, memRes);
    const auto readerA = readBlob<rdf::RigDefinitionBinaryStreamReader>(streamA.get(), memRes);
    if (!readerA) {
        return refuse(readRefused("verifyRDFRoundTrip", "input rdf read failed"));
    }
    const auto formatExtension = attachFormatExtension(*fragment, memRes);
    if (!fragment->validate(dna3::ValidationTier::Structural)) {
        return refuse("intermediate dna3::Fragment failed validate(Structural)");
    }
    // The reader consumes the stream the export wrote; a payload copy is still
    // needed for the byte compares and as the second pass's input.
    auto roundTripped = pma::makeScoped<trio::MemoryStream>(memRes);
    if (!exportRDFStream(*fragment, roundTripped.get(), &toRt, nullptr, memRes)) {
        return refuse("dna3->rdf conversion failed");
    }
    auto roundTrippedBytes = drain(*roundTripped, memRes);
    report.outputSize = roundTrippedBytes.size();
    const auto readerB = readBlob<rdf::RigDefinitionBinaryStreamReader>(roundTripped.get(), memRes);
    if (!readerB) {
        return refuse(readRefused("verifyRDFRoundTrip", "round-tripped rdf read failed"));
    }

    // The per-LOD PSD net listing and the not-yet-round-tripped blend-shape-channel
    // per-LOD mapping are reported inside the categorized compare;
    // structuralMatch gates on genuine loss only.
    compareRDFReaders(*readerA, *readerB, &toRt);
    report.structuralMatch = toRt.numEntries(Report::Type::Content) == heldContent;
    report.byteEqual = byteEqual(rdf, {roundTrippedBytes.data(), roundTrippedBytes.size()}, &report.firstByteDiffOffset);

    // Byte-stability gate: RT -> RT2 must be a byte-equal fixed point.
    auto fragment2 = makeEmptyFragment(memRes);
    if (!fragment2 || !importRDFBytes(roundTrippedBytes, fragment2.get(), &toRt2, nullptr, memRes)) {
        return refuse("rdf->dna3 (second pass) failed");
    }
    auto roundTripped2 = pma::makeScoped<trio::MemoryStream>(memRes);
    if (!exportRDFStream(*fragment2, roundTripped2.get(), &toRt2, nullptr, memRes)) {
        return refuse("dna3->rdf (second pass) failed");
    }
    auto roundTrippedBytes2 = drain(*roundTripped2, memRes);
    report.rt2Size = roundTrippedBytes2.size();
    const auto readerC = readBlob<rdf::RigDefinitionBinaryStreamReader>(roundTripped2.get(), memRes);
    if (!readerC) {
        return refuse(readRefused("verifyRDFRoundTrip", "round-tripped rdf (second pass) read failed"));
    }

    report.rtByteStable = byteEqual({roundTrippedBytes.data(), roundTrippedBytes.size()},
                                    {roundTrippedBytes2.data(), roundTrippedBytes2.size()},
                                    &report.rtToRt2FirstByteDiffOffset);
    const std::size_t converted = toRt2.length();
    const std::size_t content = toRt2.numEntries(Report::Type::Content);
    const std::size_t reencoded = toRt2.numEntries(Report::Type::Reencoded);
    compareRDFReaders(*readerB, *readerC, &toRt2);
    const std::size_t compared = toRt2.length() - converted;
    report.rtSemanticStable = toRt2.numEntries(Report::Type::Content) == content;
    report.rtReencodedStable = compared != 0u && toRt2.numEntries(Report::Type::Reencoded) - reencoded == compared;

    report.ok = true;
    return report;
}

bool dnaEqualUpToGUIToRawOrder(av::ConstArrayView<char> a, av::ConstArrayView<char> b, pma::MemoryResource* memRes) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const pma::PolyAllocator<char> alloc{memRes};
    const auto grouped = [memRes, &alloc](const dna::BinaryStreamReader& reader) {
        auto stream = pma::makeScoped<trio::MemoryStream>(memRes);
        auto writer = pma::makeScoped<dna::BinaryStreamWriter>(stream.get(), memRes);
        writer->setFrom(&reader, dna::DataLayer::All, dna::UnknownLayerPolicy::Preserve, memRes);
        impl::setDNAGUIToRawList(*writer, impl::groupedByComponent(impl::dnaGUIToRawList(reader, alloc), alloc));
        writer->write();
        stream->seek(0);
        pma::Vector<char> bytes{static_cast<std::size_t>(stream->size()), char{}, alloc};
        if (!bytes.empty()) {
            stream->read(bytes.data(), bytes.size());
        }
        return bytes;
    };
    const auto streamA = streamOf(a, memRes);
    const auto readerA = readBlob<dna::BinaryStreamReader>(streamA.get(), dna::Configuration{}, memRes);
    const auto streamB = streamOf(b, memRes);
    const auto readerB = readBlob<dna::BinaryStreamReader>(streamB.get(), dna::Configuration{}, memRes);
    if (!readerA || !readerB) {
        return false;
    }
    const auto verdict =
        impl::compareLegacyGUIToRawLists(impl::dnaGUIToRawList(*readerA, alloc), impl::dnaGUIToRawList(*readerB, alloc), alloc);
    if (verdict != impl::GUIToRawListVerdict::Same && verdict != impl::GUIToRawListVerdict::Reordered) {
        return false;
    }
    return grouped(*readerA) == grouped(*readerB);
    N2IO_IGNORE_USELESS_CAST_POP
}

}  // namespace dna3tools
