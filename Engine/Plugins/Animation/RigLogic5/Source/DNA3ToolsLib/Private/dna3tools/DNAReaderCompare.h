// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// dna3tools::compareDNAReaders: reader-API equality check over dna::Reader
// across every layer, accumulating every divergence into a categorized
// Report. Structural equality is the prerequisite for byte-equal.

#include "dna3tools/ReaderCompareCommon.h"

#include <dna/Defs.h>
#include <dna/Reader.h>
#include <dna/types/Aliases.h>

#include <n2io/Macros.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstdint>
#include <cstdio>
#include <cstring>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {
namespace detail {

// Bit-exact array check. `where` is the reader getter that produced the arrays.
template<class VA, class VB>
inline void checkArr(Report& report, const char* where, VA va, VB vb) {
    if (!memcmpEq(va, vb)) {
        addEntry(report, Report::Code::ArrayMismatch, where, "array mismatch");
    }
}

// Per-layer comparators: each appends every divergence it finds to `report`.
// `flags` is the expected side's whole reader: a joint whose rotation flag is
// Quaternion has its rotation triples (neutral, joint-group rotation rows per
// column, RBF pose rotation outputs) compared as rotations within the
// re-encoding tolerance. The
// flags themselves are compared byte-exact, so a flag the two sides disagree
// on is Content whichever side carries Quaternion.

void compareDescriptor(Report& report, const dna::DescriptorReader& a, const dna::DescriptorReader& b);

void compareDefinition(Report& report, const dna::DefinitionReader& a, const dna::DefinitionReader& b, const dna::Reader& flags);

void compareBehavior(Report& report,
                     const dna::BehaviorReader& a,
                     const dna::BehaviorReader& b,
                     std::uint16_t numLODs,
                     const dna::Reader& flags);

void compareJointBehaviorMetadata(Report& report,
                                  const dna::JointBehaviorMetadataReader& a,
                                  const dna::JointBehaviorMetadataReader& b,
                                  std::uint16_t numJoints);

void compareTwistSwingBehavior(Report& report, const dna::TwistSwingBehaviorReader& a, const dna::TwistSwingBehaviorReader& b);

void compareRBFBehavior(Report& report,
                        const dna::RBFBehaviorReader& a,
                        const dna::RBFBehaviorReader& b,
                        std::uint16_t numLODs,
                        const dna::Reader& flags);

void compareMLBehavior(Report& report,
                       const dna::MachineLearnedBehaviorReader& a,
                       const dna::MachineLearnedBehaviorReader& b,
                       std::uint16_t numLODs,
                       std::uint16_t numMeshes);

// `netA` / `netB` supply the network layer shapes the MLP parameter
// normalisation needs (see cmpMLPParameters); `rigB` the round trip's
// descriptor convention an incomplete source convention must come back as.
void compareMLBehaviorExt(Report& report,
                          const dna::MachineLearnedBehaviorExtReader& a,
                          const dna::MachineLearnedBehaviorExtReader& b,
                          const dna::MachineLearnedBehaviorReader& netA,
                          const dna::MachineLearnedBehaviorReader& netB,
                          const dna::DescriptorReader& rigB,
                          std::uint16_t numLODsA,
                          std::uint16_t numLODsB);

void compareGeometry(Report& report, const dna::GeometryReader& a, const dna::GeometryReader& b, std::uint16_t numMeshes);

}  // namespace detail

// compareDNAReaders() itself is defined in src/dna3tools/Compare.cpp.

}  // namespace dna3tools
