// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// dna3tools round-trip verification API: round-trips a legacy DNA or RDF byte
// blob through DNA3 in-process and reports structural + byte-level fidelity.
// The library form of the `verify-roundtrip` tool.

#include <dna3tools/Defs.h>
#include <dna3tools/Report.h>

#include <arrayview/ArrayView.h>

#include <pma/MemoryResource.h>

#include <n2io/Macros.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

// Outcome of a single round-trip verification: the comparison fields
// describe fidelity where `ok`.
struct RoundTripReport {
    bool ok = false;  // pipeline ran end-to-end
    // The step that failed, a string literal; null where `ok`, and in a
    // report no verification has filled.
    const char* error = nullptr;

    // The INPUT -> RT compare verdict: no Content divergence.
    bool structuralMatch = false;

    bool byteEqual = false;  // input and round-trip are byte-identical
    std::size_t inputSize = 0;
    std::size_t outputSize = 0;
    std::size_t firstByteDiffOffset = 0;  // meaningful only when !byteEqual

    // RT -> RT2 fixed-point checks: both formats canonicalize the byte layout on
    // export, so RT == RT2 - not RT == input - is the determinism guarantee.
    bool rtByteStable = false;      // RT == RT2 byte-equal
    bool rtSemanticStable = false;  // RT == RT2 with no Content divergence
    // RT == RT2 up to re-encoded rotations alone (every compare divergence
    // Reencoded; the conversion's own entries are discounted): the fixed
    // point a rig with Quaternion-flagged joints holds.
    bool rtReencodedStable = false;
    std::size_t rt2Size = 0;
    std::size_t rtToRt2FirstByteDiffOffset = 0;

    explicit operator bool() const {
        return ok;
    }
};

// Round-trip a legacy DNA blob (DNA -> DNA3 -> DNA), compare against the
// original via the reader API, and check the RT -> RT2 byte-stable fixed point.
// The DNA3 leg imports alone: a rewritten half rotation has no legacy
// spelling, so the half-rotation pass never enters a round trip.
// `inputVsRt` receives the INPUT -> RT reader-API compare, every divergence
// categorized, behind every entry the
// INPUT -> DNA3 import and the DNA3 -> RT export recorded; `rtVsRt2` the
// RT -> RT2 compare across all layers, behind the RT2 import's and export's
// entries. A null one means the caller does not want those entries; on
// failure the reports are as they were handed in but for the
// ValidationError entries of an export the validation gate refused. The verdicts judge this
// call's entries alone, whatever a report held before. No compare is handed
// a blob its reader refuses: a read an import makes fails the call under
// the import's error and note, the verifier's own - of the input behind its
// import, of a round-tripped blob - under an error naming the read, the
// reader's message told on stderr.
DNA3TOOLS_API RoundTripReport verifyDNARoundTrip(av::ConstArrayView<char> dnaBytes,
                                                 Report* inputVsRt,
                                                 Report* rtVsRt2,
                                                 pma::MemoryResource* memRes = nullptr);

// Same contract as verifyDNARoundTrip, for a legacy RDF blob (RDF -> DNA3 -> RDF).
DNA3TOOLS_API RoundTripReport verifyRDFRoundTrip(av::ConstArrayView<char> rdfBytes,
                                                 Report* inputVsRt,
                                                 Report* rtVsRt2,
                                                 pma::MemoryResource* memRes = nullptr);

// Whether two legacy DNA blobs differ in nothing but how their GUI-to-raw
// lists interleave the entries of unrelated controls - the one order a
// fragment does not keep: the lists read alike to the legacy evaluators
// (the same entries; those of the controls one mapping joins in the same
// order and the same spans) and the blobs are byte-equal once the export's
// writer rewrites each with that list alone in one order. False for a
// blob the DNA reader refuses.
DNA3TOOLS_API bool dnaEqualUpToGUIToRawOrder(av::ConstArrayView<char> a,
                                             av::ConstArrayView<char> b,
                                             pma::MemoryResource* memRes = nullptr);

}  // namespace dna3tools
