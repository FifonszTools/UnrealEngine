// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationContext.h"

#include "dna3algo/Common.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/views/BlendShapeTargetProxy.h>
#include <dna3/views/BlendShapeTargets.h>
#include <dna3/views/MeshBlendShapeChannelMappings.h>
#include <dna3/views/MeshGeometries.h>
#include <dna3/views/MeshGeometryProxy.h>
#include <dna3/views/MeshShaderAssignments.h>
#include <dna3/views/MeshSkinProxy.h>
#include <dna3/views/MeshSkins.h>
#include <dna3/views/MeshSymmetries.h>
#include <dna3/views/MeshSymmetryProxy.h>
#include <dna3/views/Meshes.h>
#include <dna3/views/ShaderInputProxy.h>
#include <dna3/views/ShaderParameterProxy.h>
#include <dna3/views/Shaders.h>
#include <dna3/views/SplitMapMaskProxy.h>
#include <dna3/views/SplitMapMasks.h>
#include <dna3/views/UVSets.h>

#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

// Every mesh a validated mesh table holds -> its numVertices.
PidToLength collectVertexLengths(const Context& ctx) {
    auto vertexLengths = impl::makeHashed<PidToLength>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        for (const auto chunk : ctx.frames[fx].chunkIds) {
            const auto meshes = f.meshes(chunk);
            const auto ids = meshes.ids();
            const auto numVertices = meshes.numVertices();
            for (LengthType m = 0; m < ids.length() && m < numVertices.length(); ++m) {
                if (!isNull(ids[m])) {
                    vertexLengths.emplace(ids[m], numVertices[m]);
                }
            }
        }
    }
    return vertexLengths;
}

}  // namespace

const PidToLength& Context::vertexLengths() const {
    return cachedVertexLengths.fill(*this, &collectVertexLengths);
}

namespace {

void checkMeshSymmetriesFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    const bool shapes = ctx.config.selects(IssueType::Shapes);
    const bool values = ctx.config.selects(IssueType::Values);
    const bool symmetry = ctx.config.selects(IssueType::Symmetry);
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        if (!unitAdmitted(ctx, frame, dna3::units::meshSymmetry, chunk)) {
            continue;
        }
        const auto entries = f.meshSymmetries(chunk).symmetries();
        const auto entryLength = entries.length();
        for (LengthType m = 0; m < entryLength && reporter.keepWalking(); ++m) {
            const auto entry = entries[m];
            if (!objectAdmitted(ctx, entry.meshId())) {
                continue;
            }
            const auto pairings = entry.vertexPairings();
            const auto sides = entry.vertexSides();
            const auto length = pairings.length();
            if (shapes) {
                const PidToLength& vertexLengths = ctx.vertexLengths();
                const auto vertices = vertexLengths.find(entry.meshId());
                if (vertices != vertexLengths.end() && vertices->second != length) {
                    Issue issue = makeIssue(IssueCode::NumMeshSymmetryVertices, chunk, "vertexPairings");
                    issue.severity = Severity::Warning;
                    issue.object = entry.meshId();
                    issue.index = m;
                    issue.subIndex = vertices->second;
                    reporter.report(issue);
                }
            }
            if (sides.length() != length || (!values && !symmetry)) {
                continue;
            }
            for (LengthType v = 0; v < length && reporter.keepWalking(); ++v) {
                const auto paired = pairings[v];
                const auto side = sides[v];
                if (paired == v) {
                    if (symmetry && side != dna3::SymmetrySide::Center && side != dna3::SymmetrySide::NoSymmetry) {
                        Issue issue = makeIssue(IssueCode::MeshSymmetrySideInvalid, chunk, "vertexSides");
                        issue.severity = Severity::Warning;
                        issue.object = entry.meshId();
                        issue.index = m;
                        issue.subIndex = v;
                        reporter.report(issue);
                    }
                    continue;
                }
                if (paired >= length) {
                    if (values) {
                        Issue issue = makeIssue(IssueCode::MeshSymmetryPairingRange, chunk, "vertexPairings");
                        issue.object = entry.meshId();
                        issue.index = m;
                        issue.subIndex = v;
                        reporter.report(issue);
                    }
                    continue;
                }
                if (!symmetry) {
                    continue;
                }
                if (side != dna3::SymmetrySide::Left && side != dna3::SymmetrySide::Right) {
                    Issue issue = makeIssue(IssueCode::MeshSymmetrySideInvalid, chunk, "vertexSides");
                    issue.severity = Severity::Warning;
                    issue.object = entry.meshId();
                    issue.index = m;
                    issue.subIndex = v;
                    reporter.report(issue);
                }
                if (pairings[paired] != v) {
                    Issue issue = makeIssue(IssueCode::MeshSymmetryNotReciprocal, chunk, "vertexPairings");
                    issue.severity = Severity::Warning;
                    issue.object = entry.meshId();
                    issue.index = m;
                    issue.subIndex = v;
                    reporter.report(issue);
                }
            }
        }
    }
}

}  // namespace

void checkMeshSymmetries(const Context& ctx, Reporter& reporter) {
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        checkMeshSymmetriesFrame(ctx, reporter, ctx.frames[fx]);
    }
}

namespace {

void reportGeometry(Reporter& reporter,
                    IssueCode code,
                    std::uint32_t chunk,
                    const char* field,
                    PersistentId meshId,
                    LengthType index,
                    LengthType subIndex) {
    Issue issue = makeIssue(code, chunk, field);
    issue.object = meshId;
    issue.index = index;
    issue.subIndex = subIndex;
    reporter.report(issue);
}

}  // namespace

void reportRecord(Reporter& reporter,
                  IssueCode code,
                  std::uint32_t chunk,
                  const char* field,
                  PersistentId object,
                  PersistentId reference,
                  LengthType index,
                  LengthType subIndex) {
    Issue issue = makeIssue(code, chunk, field);
    issue.object = object;
    issue.reference = reference;
    issue.index = index;
    issue.subIndex = subIndex;
    reporter.report(issue);
}

namespace {

UVSetUse collectUVSetUse(const Context& ctx) {
    UVSetUse use{impl::makeHashed<PidToIds>(ctx.alloc), impl::makeHashed<PidToIds>(ctx.alloc)};
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        for (const auto chunk : ctx.frames[fx].chunkIds) {
            const auto geometries = f.meshGeometries(chunk).geometries();
            const auto geometryLength = geometries.length();
            for (LengthType g = 0; g < geometryLength; ++g) {
                const auto entry = geometries[g];
                if (isNull(entry.meshId())) {
                    continue;
                }
                const auto ids = entry.uvSetIds();
                const auto fresh = impl::makeVec<PersistentId>(ctx.alloc);
                auto& carried = use.carried.emplace(entry.meshId(), fresh).first->second;
                const auto idLength = ids.length();
                for (LengthType s = 0; s < idLength; ++s) {
                    carried.push_back(ids[s]);
                }
            }
        }
        const auto shaders = f.shaders();
        const auto shaderIds = shaders.ids();
        const auto inputs = shaders.inputs();
        const auto shaderLength = inputs.length();
        for (LengthType s = 0; s < shaderLength; ++s) {
            // A null id keys nothing: it would merge every unidentified shader
            // into one entry and match a null assignment.
            const auto id = idAt(shaderIds, s);
            if (isNull(id)) {
                continue;
            }
            const auto fresh = impl::makeVec<PersistentId>(ctx.alloc);
            auto& sampled = use.sampled.emplace(id, fresh).first->second;
            const auto slotInputs = inputs[s];
            const auto inputLength = slotInputs.length();
            for (LengthType i = 0; i < inputLength; ++i) {
                sampled.push_back(slotInputs[i].uvSetId());
            }
        }
    }
    return use;
}

}  // namespace

const UVSetUse& Context::uvSetUse() const {
    return cachedUVSetUse.fill(*this, &collectUVSetUse);
}

namespace {

// What one entry's pool findings name.
struct PoolSubject {
    IssueCode unpacked;
    IssueCode range;
    const char* offsetsField;
    const char* poolField;
    std::uint32_t chunk;
    PersistentId meshId;
    LengthType entry;
};

// The packing check of one entry's spans, shared by the three geometry
// pools.
struct PoolPacking {
    std::uint64_t packedEnd;  // where the next span must begin
    bool packingReported;
    bool spanReported;

    // Whether span `index` lies inside a pool of `pool` entries.
    bool checkSpan(Reporter& reporter,
                   bool shapes,
                   bool values,
                   const PoolSubject& subject,
                   std::uint64_t begin,
                   std::uint64_t length,
                   LengthType pool,
                   LengthType index) {
        if (shapes && !packingReported && begin != packedEnd) {
            reportGeometry(reporter, subject.unpacked, subject.chunk, subject.offsetsField, subject.meshId, subject.entry, index);
            packingReported = true;
        }
        packedEnd += length;
        if (begin + length <= pool) {
            return true;
        }
        if (values && !spanReported) {
            reportGeometry(reporter, subject.range, subject.chunk, subject.offsetsField, subject.meshId, subject.entry, index);
        }
        spanReported = true;
        return false;
    }

    // After the last span, with the offsets column's length.
    void checkPool(Reporter& reporter, bool shapes, const PoolSubject& subject, LengthType pool, LengthType columnLength) const {
        if (shapes && !packingReported && packedEnd != pool) {
            reportGeometry(reporter,
                           subject.unpacked,
                           subject.chunk,
                           subject.poolField,
                           subject.meshId,
                           subject.entry,
                           columnLength);
        }
    }
};

void checkGeometryFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    const bool references = ctx.config.selects(IssueType::References);
    const bool shapes = ctx.config.selects(IssueType::Shapes);
    const bool values = ctx.config.selects(IssueType::Values);
    const bool uniqueness = ctx.config.selects(IssueType::Uniqueness);
    const bool coverage = ctx.config.selects(IssueType::Coverage);
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        if ((coverage || shapes || values) && unitAdmitted(ctx, frame, dna3::units::meshGeometry, chunk)) {
            const auto entries = f.meshGeometries(chunk).geometries();
            const auto entryLength = entries.length();
            for (LengthType m = 0; m < entryLength && reporter.keepWalking(); ++m) {
                const auto entry = entries[m];
                const auto meshId = entry.meshId();
                if (!objectAdmitted(ctx, meshId)) {
                    continue;
                }
                const auto normals = entry.normals().length();
                const auto uvSetIds = entry.uvSetIds();
                const auto uvSetIdLength = uvSetIds.length();
                const auto uvSets = entry.uvs();
                const auto numUVSets = uvSets.length();
                // Sets are few: the pairwise scan is cheaper than a set.
                for (LengthType s = 0; coverage && s < uvSetIdLength && reporter.keepWalking(); ++s) {
                    const auto id = uvSetIds[s];
                    bool invalid = isNull(id);
                    for (LengthType earlier = 0; !invalid && earlier < s; ++earlier) {
                        invalid = uvSetIds[earlier] == id;
                    }
                    if (invalid) {
                        reportGeometry(reporter, IssueCode::MeshUVSetIdInvalid, chunk, "uvSetIds", meshId, m, s);
                    }
                }
                if (!shapes && !values) {
                    continue;
                }
                // The one uvIndex indexes every set: the shortest bounds it,
                // and an empty one among non-empty ones leaves it unbound -
                // that defect is the length finding's alone.
                LengthType uvs = numUVSets != 0u ? uvSets[0].length() : 0u;
                bool uvSetsReported = false;
                for (LengthType s = 1; s < numUVSets; ++s) {
                    const auto length = uvSets[s].length();
                    if (shapes && length != uvSets[0].length() && !uvSetsReported) {
                        reportGeometry(reporter, IssueCode::MeshGeometryColumnLength, chunk, "uvs", meshId, m, s);
                        uvSetsReported = true;
                    }
                    uvs = length < uvs ? length : uvs;
                }
                const auto offsets = entry.faceOffsets();
                const auto lengths = entry.faceLengths();
                if (offsets.length() != lengths.length()) {
                    if (shapes) {
                        reportGeometry(reporter, IssueCode::MeshGeometryColumnLength, chunk, "faceOffsets", meshId, m, 0u);
                    }
                    continue;
                }
                const auto pool = entry.faceVertexLayoutIndices();
                const auto numPools = pool.length();
                const auto numFaces = offsets.length();
                const PoolSubject subject{IssueCode::MeshGeometryPoolUnpacked,
                                          IssueCode::MeshGeometryIndexRange,
                                          "faceOffsets",
                                          "faceVertexLayoutIndices",
                                          chunk,
                                          meshId,
                                          m};
                // Read through the resolved columns: the handle tests its
                // data cache on every index.
                const std::uint32_t* spanOffsets = offsets.data();
                const std::uint32_t* spanLengths = lengths.data();
                PoolPacking packing{};
                for (LengthType face = 0; face < numFaces; ++face) {
                    packing.checkSpan(reporter, shapes, values, subject, spanOffsets[face], spanLengths[face], numPools, face);
                }
                packing.checkPool(reporter, shapes, subject, numPools, numFaces);
                if (!values) {
                    continue;
                }
                // Face entries index vertexLayouts - except on definition-only
                // imports, where the layouts stay empty and the entries are
                // raw vertex indices. A vertex index reads the resident
                // position pool and is bound by it, without one by the
                // mesh's numVertices.
                const PidToLength& vertexLengths = ctx.vertexLengths();
                const auto declared = vertexLengths.find(meshId);
                const auto positions = entry.positions().length();
                const bool verticesBound = positions != 0u || declared != vertexLengths.end();
                const LengthType vertices = positions != 0u ? positions : (verticesBound ? declared->second : 0u);
                const auto layouts = entry.vertexLayouts();
                const auto numLayouts = layouts.length();
                if (numLayouts != 0u || verticesBound) {
                    const auto faceIndexBound = numLayouts != 0u ? numLayouts : vertices;
                    for (LengthType k = 0; k < numPools; ++k) {
                        if (pool[k] >= faceIndexBound) {
                            reportGeometry(reporter,
                                           IssueCode::MeshGeometryIndexRange,
                                           chunk,
                                           "faceVertexLayoutIndices",
                                           meshId,
                                           m,
                                           k);
                            break;
                        }
                    }
                }
                // Only non-empty normal / UV pools bind: a mesh authored
                // without them leaves those layout slots unbound.
                for (LengthType v = 0; v < numLayouts; ++v) {
                    const auto layout = layouts[v];
                    if ((verticesBound && layout.positionIndex >= vertices) || (uvs != 0u && layout.uvIndex >= uvs) ||
                        (normals != 0u && layout.normalIndex >= normals)) {
                        reportGeometry(reporter, IssueCode::MeshGeometryIndexRange, chunk, "vertexLayouts", meshId, m, v);
                        break;
                    }
                }
            }
        }
        if (references && unitAdmitted(ctx, frame, dna3::units::meshShaderAssignment, chunk)) {
            // A shader's inputs against the sets of each mesh it dresses in
            // this chunk, wherever the two are defined; a dangling shader or
            // mesh is DanglingReference's subject.
            const UVSetUse& uvSetUse = ctx.uvSetUse();
            const auto assignments = f.meshShaderAssignments(chunk).assignments();
            const auto assignmentLength = assignments.length();
            for (LengthType a = 0; a < assignmentLength && reporter.keepWalking(); ++a) {
                const auto assignment = assignments[a];
                if (isNull(assignment.shaderId) || isNull(assignment.meshId) || !objectAdmitted(ctx, assignment.shaderId)) {
                    continue;
                }
                const auto sampledIt = uvSetUse.sampled.find(assignment.shaderId);
                const auto carriedIt = uvSetUse.carried.find(assignment.meshId);
                if (sampledIt == uvSetUse.sampled.end() || carriedIt == uvSetUse.carried.end() || carriedIt->second.empty()) {
                    continue;
                }
                const auto& carried = carriedIt->second;
                const auto& sampled = sampledIt->second;
                for (std::size_t i = 0; i < sampled.size(); ++i) {
                    if (isNull(sampled[i])) {
                        continue;
                    }
                    bool present = false;
                    for (std::size_t k = 0; k < carried.size() && !present; ++k) {
                        present = carried[k] == sampled[i];
                    }
                    if (!present) {
                        Issue issue = makeIssue(IssueCode::ShaderInputUVSetAbsent, chunk, "uvSetId");
                        issue.object = assignment.shaderId;
                        issue.reference = assignment.meshId;
                        issue.index = a;
                        N2IO_IGNORE_USELESS_CAST_PUSH
                        issue.subIndex = static_cast<LengthType>(i);
                        N2IO_IGNORE_USELESS_CAST_POP
                        reporter.report(issue);
                    }
                }
            }
        }
        if ((shapes || values || uniqueness) && unitAdmitted(ctx, frame, dna3::units::meshSkin, chunk)) {
            const auto entries = f.meshSkins(chunk).skins();
            const auto entryLength = entries.length();
            for (LengthType m = 0; m < entryLength && reporter.keepWalking(); ++m) {
                const auto entry = entries[m];
                const auto meshId = entry.meshId();
                if (!objectAdmitted(ctx, meshId)) {
                    continue;
                }
                const auto weights = entry.weights();
                const auto joints = entry.jointIds();
                if (weights.length() != joints.length()) {
                    if (shapes) {
                        reportGeometry(reporter, IssueCode::SkinWeightColumnLength, chunk, "weights", meshId, m, 0u);
                    }
                    continue;
                }
                const auto offsets = entry.influenceOffsets();
                const auto lengths = entry.influenceLengths();
                if (offsets.length() != lengths.length()) {
                    continue;
                }
                if (shapes) {
                    const PidToLength& vertexLengths = ctx.vertexLengths();
                    const auto vertices = vertexLengths.find(meshId);
                    if (vertices != vertexLengths.end() && vertices->second != offsets.length()) {
                        reportGeometry(reporter,
                                       IssueCode::SkinWeightColumnLength,
                                       chunk,
                                       "influenceOffsets",
                                       meshId,
                                       m,
                                       vertices->second);
                    }
                }
                const auto pool = weights.length();
                const auto vertexLength = offsets.length();
                const PoolSubject subject{IssueCode::SkinWeightPoolUnpacked,
                                          IssueCode::SkinWeightIndexRange,
                                          "influenceOffsets",
                                          "weights",
                                          chunk,
                                          meshId,
                                          m};
                PoolPacking packing{};
                bool rangeReported = false;
                bool sumReported = false;
                bool duplicateReported = false;
                for (LengthType v = 0; v < vertexLength && reporter.keepWalking(); ++v) {
                    const auto offset = offsets[v];
                    const auto length = lengths[v];
                    if (!packing.checkSpan(reporter, shapes, values, subject, offset, length, pool, v)) {
                        continue;
                    }
                    if (!values && !uniqueness) {
                        continue;
                    }
                    float sum = 0.0f;
                    for (std::uint32_t k = 0; k < length; ++k) {
                        const float weight = weights[offset + k];
                        sum += weight;
                        if (values && !rangeReported && outsideUnitRange(weight)) {
                            Issue issue = makeIssue(IssueCode::SkinWeightRange, chunk, "weights");
                            issue.object = meshId;
                            issue.index = m;
                            issue.subIndex = v;
                            issue.measure = weight;
                            reporter.report(issue);
                            rangeReported = true;
                        }
                        if (uniqueness && !duplicateReported) {
                            const PersistentId* influences = joints.data() + offset;
                            const PersistentId joint = influences[k];
                            for (std::uint32_t previous = 0; previous < k; ++previous) {
                                if (influences[previous] == joint) {
                                    Issue issue = makeIssue(IssueCode::SkinWeightDuplicateJoint, chunk, "jointIds");
                                    issue.severity = Severity::Warning;
                                    issue.object = meshId;
                                    issue.reference = joint;
                                    issue.index = m;
                                    issue.subIndex = v;
                                    reporter.report(issue);
                                    duplicateReported = true;
                                    break;
                                }
                            }
                        }
                    }
                    const float kSumTolerance = 1e-3f;
                    if (values && !sumReported && length != 0u && !(sum >= 1.0f - kSumTolerance && sum <= 1.0f + kSumTolerance)) {
                        Issue issue = makeIssue(IssueCode::SkinWeightSumNotNormalized, chunk, "weights");
                        issue.severity = Severity::Warning;
                        issue.object = meshId;
                        issue.index = m;
                        issue.subIndex = v;
                        issue.measure = sum;
                        reporter.report(issue);
                        sumReported = true;
                    }
                }
                packing.checkPool(reporter, shapes, subject, pool, vertexLength);
            }
        }
        if ((shapes || values) && unitAdmitted(ctx, frame, dna3::units::blendShapeTargets, chunk)) {
            const auto entries = f.blendShapeTargets(chunk).targets();
            const auto entryLength = entries.length();
            for (LengthType m = 0; m < entryLength && reporter.keepWalking(); ++m) {
                const auto entry = entries[m];
                const auto meshId = entry.meshId();
                if (!objectAdmitted(ctx, meshId)) {
                    continue;
                }
                const auto targetOffsets = entry.targetOffsets();
                const auto targetLengths = entry.targetLengths();
                if (entry.blendShapeChannelIds().length() != targetOffsets.length() ||
                    targetLengths.length() != targetOffsets.length()) {
                    continue;
                }
                const auto vertexIndices = entry.vertexIndices();
                const auto pool = vertexIndices.length();
                if (entry.deltas().length() != pool) {
                    if (shapes) {
                        reportGeometry(reporter, IssueCode::BlendShapeTargetColumnLength, chunk, "vertexIndices", meshId, m, 0u);
                    }
                    continue;
                }
                const auto numTargets = targetOffsets.length();
                const PoolSubject subject{IssueCode::BlendShapeTargetPoolUnpacked,
                                          IssueCode::BlendShapeTargetIndexRange,
                                          "targetOffsets",
                                          "vertexIndices",
                                          chunk,
                                          meshId,
                                          m};
                PoolPacking packing{};
                bool orderReported = false;
                for (LengthType t = 0; t < numTargets && reporter.keepWalking(); ++t) {
                    const auto offset = targetOffsets[t];
                    const auto length = targetLengths[t];
                    if (!packing.checkSpan(reporter, shapes, values, subject, offset, length, pool, t)) {
                        continue;
                    }
                    for (std::uint32_t k = 1; shapes && k < length && !orderReported; ++k) {
                        if (vertexIndices[offset + k - 1u] > vertexIndices[offset + k]) {
                            reportGeometry(reporter,
                                           IssueCode::BlendShapeTargetVertexOrder,
                                           chunk,
                                           "vertexIndices",
                                           meshId,
                                           m,
                                           offset + k);
                            orderReported = true;
                        }
                    }
                }
                packing.checkPool(reporter, shapes, subject, pool, numTargets);
                if (!values) {
                    continue;
                }
                const PidToLength& vertexLengths = ctx.vertexLengths();
                const auto vertices = vertexLengths.find(meshId);
                if (vertices != vertexLengths.end()) {
                    for (LengthType k = 0; k < pool; ++k) {
                        if (vertexIndices[k] >= vertices->second) {
                            reportGeometry(reporter, IssueCode::BlendShapeTargetIndexRange, chunk, "vertexIndices", meshId, m, k);
                            break;
                        }
                    }
                }
            }
        }
        if (shapes && unitAdmitted(ctx, frame, dna3::units::splitMapMask, chunk)) {
            const PidToLength& vertexLengths = ctx.vertexLengths();
            const auto entries = f.splitMapMasks(chunk).masks();
            const auto entryLength = entries.length();
            for (LengthType m = 0; m < entryLength && reporter.keepWalking(); ++m) {
                const auto entry = entries[m];
                const auto meshId = entry.meshId();
                if (isNull(meshId) || !objectAdmitted(ctx, meshId)) {
                    continue;
                }
                const auto vertices = vertexLengths.find(meshId);
                if (vertices != vertexLengths.end() && entry.weights().length() != vertices->second) {
                    reportGeometry(reporter, IssueCode::SplitMapMaskColumnLength, chunk, "weights", meshId, m, vertices->second);
                }
            }
        }
    }
}

// A (first, second) pair seen before in `pairs`; records it otherwise. The
// scan compares the half holding the ordinal first: one asset's ids share
// the other, and the order operator== leaves to the compiler costs two
// instructions a compare where it picks that one (measured: 3.3 percent of
// a validate on a real rig).
bool pairSeen(PidToIds& pairs, PersistentId first, PersistentId second, const pma::PolyAllocator<char>& alloc) {
    auto it = pairs.find(first);
    if (it == pairs.end()) {
        const auto fresh = impl::makeVec<PersistentId>(alloc);
        it = pairs.emplace(first, fresh).first;
    }
    for (std::size_t i = 0; i < it->second.size(); ++i) {
        if (it->second[i].lo == second.lo && it->second[i].hi == second.hi) {
            return true;
        }
    }
    it->second.push_back(second);
    return false;
}

const MeshPayload kNoMeshPayload{0u, 0u, 0u, false, 0u, false, false, false};

// The mesh whose one entry of its kind `entry` is; null: no mesh's.
PersistentId payloadMesh(const n2io::Proxy<const dna3::MeshGeometry>& entry) {
    return entry.meshId();
}

PersistentId payloadMesh(const n2io::Proxy<const dna3::MeshSkin>& entry) {
    return entry.influenceLengths().length() != 0u ? entry.meshId() : PersistentId{};
}

PersistentId payloadMesh(const n2io::Proxy<const dna3::BlendShapeTarget>& entry) {
    return entry.meshId();
}

// The payload of `mesh`, its entry of the kind `resident` flags noted: a
// second entry of the kind is a repeat. `out` is never null.
MeshPayload& notePayload(PersistentId mesh, bool MeshPayload::* resident, MeshPayloads* out) {
    auto& payload = out->byMesh.emplace(mesh, kNoMeshPayload).first->second;
    out->repeated = out->repeated || payload.*resident;
    payload.*resident = true;
    return payload;
}

// The uv pool a mesh's numUVs counts is the "uv0" set's, else the first.
LengthType uvLengthOf(const n2io::Proxy<const dna3::MeshGeometry>& entry, const PidSet& uv0) {
    const auto setIds = entry.uvSetIds();
    const auto pools = entry.uvs();
    const auto numPools = pools.length();
    LengthType chosen = 0u;
    for (LengthType s = 0; s < numPools && s < setIds.length(); ++s) {
        if (uv0.count(setIds[s]) != 0u) {
            chosen = s;
        }
    }
    return pools[chosen].length();
}

// `out` is never null.
void noteGeometries(n2io::Buffer<n2io::Proxy<const dna3::MeshGeometry>> geometries, const PidSet& uv0, MeshPayloads* out) {
    for (LengthType g = 0; g < geometries.length(); ++g) {
        const auto entry = geometries[g];
        const PersistentId mesh = payloadMesh(entry);
        if (isNull(mesh)) {
            continue;
        }
        MeshPayload& payload = notePayload(mesh, &MeshPayload::geometryResident, out);
        payload.positions = entry.positions().length();
        payload.faces = entry.faceLengths().length();
        if (entry.uvs().length() != 0u) {
            payload.uvs = uvLengthOf(entry, uv0);
            payload.uvsResident = payload.uvs != 0u;
        }
    }
}

// The widest influence is the widest over every skin entry of the mesh.
// `out` is never null.
void noteSkins(n2io::Buffer<n2io::Proxy<const dna3::MeshSkin>> skins, MeshPayloads* out) {
    for (LengthType k = 0; k < skins.length(); ++k) {
        const auto entry = skins[k];
        const PersistentId mesh = payloadMesh(entry);
        if (isNull(mesh)) {
            continue;
        }
        const auto lengths = entry.influenceLengths();
        const auto vertexLength = lengths.length();
        MeshPayload& payload = notePayload(mesh, &MeshPayload::skinResident, out);
        LengthType widest = payload.widestInfluence;
        for (LengthType v = 0; v < vertexLength; ++v) {
            widest = lengths[v] > widest ? lengths[v] : widest;
        }
        payload.widestInfluence = widest;
    }
}

// `out` is never null.
void noteMappedChannels(n2io::Buffer<const dna3::MeshBlendShapeChannelMapping> mappings,
                        const pma::PolyAllocator<char>& alloc,
                        MeshPayloads* out) {
    for (LengthType k = 0; k < mappings.length(); ++k) {
        const auto mapping = mappings[k];
        if (!isNull(mapping.meshId) && !isNull(mapping.blendShapeChannelId)) {
            N2IO_UNUSED(pairSeen(out->mappedChannels, mapping.meshId, mapping.blendShapeChannelId, alloc));
        }
    }
}

// `out` is never null.
void noteTargets(n2io::Buffer<n2io::Proxy<const dna3::BlendShapeTarget>> targets, MeshPayloads* out) {
    for (LengthType t = 0; t < targets.length(); ++t) {
        const PersistentId mesh = payloadMesh(targets[t]);
        if (!isNull(mesh)) {
            N2IO_UNUSED(notePayload(mesh, &MeshPayload::targetsResident, out));
        }
    }
}

MeshPayloads collectMeshPayloads(const Context& ctx) {
    MeshPayloads out{impl::makeHashed<PidToMeshPayload>(ctx.alloc),
                     false,
                     impl::makeVec<std::uint8_t>(ctx.alloc),
                     impl::makeHashed<PidToIds>(ctx.alloc)};
    // Per frame: some chunk of the fragment holds a mapping entry.
    auto mappingsResident = impl::makeVec<std::uint8_t>(ctx.alloc);
    mappingsResident.assign(ctx.frames.size(), std::uint8_t{0});
    out.mappingsInAsset.assign(ctx.frames.size(), std::uint8_t{0});
    auto uv0 = impl::makeHashed<PidSet>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const auto sets = ctx.frames[fx].fragment->uvSets();
        const auto ids = sets.ids();
        const auto names = sets.names();
        const auto length = names.length();
        for (LengthType k = 0; k < length; ++k) {
            // The name a slot holding no id retains is no set's: the null
            // id would make a geometry's null uvSetIds cell the "uv0" pool.
            const PersistentId set = idAt(ids, k);
            if (!isNull(set) && textReads(names[k], "uv0")) {
                uv0.insert(set);
            }
        }
    }
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        for (const auto chunk : ctx.frames[fx].chunkIds) {
            noteGeometries(f.meshGeometries(chunk).geometries(), uv0, &out);
            noteSkins(f.meshSkins(chunk).skins(), &out);
            noteTargets(f.blendShapeTargets(chunk).targets(), &out);
            const auto mappings = f.meshBlendShapeChannelMappings(chunk).mappings();
            if (mappings.length() != 0u) {
                mappingsResident[fx] = 1u;
            }
            noteMappedChannels(mappings, ctx.alloc, &out);
        }
    }
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        for (std::size_t fy = 0; fy < ctx.frames.size() && out.mappingsInAsset[fx] == 0u; ++fy) {
            out.mappingsInAsset[fx] =
                mappingsResident[fy] != 0u && sameAsset(*ctx.frames[fx].fragment, *ctx.frames[fy].fragment) ? 1u : 0u;
        }
    }
    return out;
}

}  // namespace

const MeshPayloads& Context::meshPayloads() const {
    return cachedMeshPayloads.fill(*this, &collectMeshPayloads);
}

namespace {

void checkMeshCountsFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    const MeshPayloads& payloads = ctx.meshPayloads();
    for (const auto chunk : frame.chunkIds) {
        if (!unitAdmitted(ctx, frame, dna3::units::meshIdTable, chunk)) {
            continue;
        }
        const auto meshes = f.meshes(chunk);
        const auto ids = meshes.ids();
        const auto numVertices = meshes.numVertices();
        const auto numUVs = meshes.numUVs();
        const auto numFaces = meshes.numFaces();
        const auto influenceCaps = meshes.maxInfluencesPerVertex();
        forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType slot) {
            const auto meshId = ids[slot];
            if (isNull(meshId)) {
                return;
            }
            const auto found = payloads.byMesh.find(meshId);
            const MeshPayload& payload = found != payloads.byMesh.end() ? found->second : kNoMeshPayload;
            if (payload.positions != 0u && numVertices[slot] != payload.positions) {
                reportGeometry(reporter, IssueCode::MeshCountMismatch, chunk, "numVertices", meshId, slot, payload.positions);
            }
            if (payload.uvsResident && numUVs[slot] != payload.uvs) {
                reportGeometry(reporter, IssueCode::MeshCountMismatch, chunk, "numUVs", meshId, slot, payload.uvs);
            }
            if (payload.faces != 0u && numFaces[slot] != payload.faces) {
                reportGeometry(reporter, IssueCode::MeshCountMismatch, chunk, "numFaces", meshId, slot, payload.faces);
            }
            if (payload.skinResident && payload.widestInfluence > influenceCaps[slot]) {
                reportGeometry(reporter,
                               IssueCode::MeshCountMismatch,
                               chunk,
                               "maxInfluencesPerVertex",
                               meshId,
                               slot,
                               payload.widestInfluence);
            }
        });
    }
}

// A mapping names its own asset's meshes - an entry naming another asset's
// is ReferenceForeignAsset's - and a split asset may carry the tier apart
// from its geometry, so the pairs are read over the asset's loaded fragments.
void checkTargetChannelsMappedFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    if (!holdsWholeAsset(ctx)) {
        return;
    }
    const MeshPayloads& payloads = ctx.meshPayloads();
    if (payloads.mappingsInAsset[frameIndexOf(ctx, frame)] == 0u) {
        return;
    }
    const dna3::Fragment& f = *frame.fragment;
    for (const auto chunk : frame.chunkIds) {
        if (!unitAdmitted(ctx, frame, dna3::units::blendShapeTargets, chunk)) {
            continue;
        }
        const auto entries = f.blendShapeTargets(chunk).targets();
        const auto entryLength = entries.length();
        for (LengthType m = 0; m < entryLength && reporter.keepWalking(); ++m) {
            const auto entry = entries[m];
            const auto meshId = entry.meshId();
            if (isNull(meshId) || !objectAdmitted(ctx, meshId)) {
                continue;
            }
            const auto found = payloads.mappedChannels.find(meshId);
            const auto channels = entry.blendShapeChannelIds();
            const auto numTargets = channels.length();
            for (LengthType t = 0; t < numTargets && reporter.keepWalking(); ++t) {
                const PersistentId blendShapeChannelId = channels[t];
                if (isNull(blendShapeChannelId)) {
                    continue;
                }
                bool listed = false;
                if (found != payloads.mappedChannels.end()) {
                    for (std::size_t i = 0; i < found->second.size() && !listed; ++i) {
                        listed = found->second[i] == blendShapeChannelId;
                    }
                }
                if (!listed) {
                    reportRecord(reporter,
                                 IssueCode::BlendShapeTargetChannelUnmapped,
                                 chunk,
                                 "blendShapeChannelIds",
                                 meshId,
                                 blendShapeChannelId,
                                 m,
                                 t);
                }
            }
        }
    }
}

// The census notes that a repeat exists; the entries are read again, in
// walk order, only then.
void reportMeshEntryRepeats(const Context& ctx, Reporter& reporter) {
    auto geometriesNamed = impl::makeHashed<PidSet>(ctx.alloc);
    auto skinsNamed = impl::makeHashed<PidSet>(ctx.alloc);
    auto targetsNamed = impl::makeHashed<PidSet>(ctx.alloc);
    const auto report = [&](std::uint32_t chunk, const char* unit, PersistentId mesh, LengthType m, PidSet& named) {
        if (isNull(mesh) || named.insert(mesh).second) {
            return;
        }
        Issue issue = makeIssue(IssueCode::AuxiliaryEntryDuplicate, chunk, "meshId");
        issue.unit = unit;
        issue.object = mesh;
        issue.index = m;
        reporter.report(issue);
    };
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        for (const auto chunk : ctx.frames[fx].chunkIds) {
            const auto geometries = f.meshGeometries(chunk).geometries();
            for (LengthType m = 0; m < geometries.length() && reporter.keepWalking(); ++m) {
                report(chunk, "meshGeometries", payloadMesh(geometries[m]), m, geometriesNamed);
            }
            const auto skins = f.meshSkins(chunk).skins();
            for (LengthType m = 0; m < skins.length() && reporter.keepWalking(); ++m) {
                report(chunk, "meshSkins", payloadMesh(skins[m]), m, skinsNamed);
            }
            const auto targets = f.blendShapeTargets(chunk).targets();
            for (LengthType m = 0; m < targets.length() && reporter.keepWalking(); ++m) {
                report(chunk, "blendShapeTargets", payloadMesh(targets[m]), m, targetsNamed);
            }
        }
    }
}

}  // namespace

void checkGeometry(const Context& ctx, Reporter& reporter) {
    const bool shapes = ctx.config.selects(IssueType::Shapes);
    const bool coverage = ctx.config.selects(IssueType::Coverage);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        checkGeometryFrame(ctx, reporter, ctx.frames[fx]);
        if (shapes) {
            checkMeshCountsFrame(ctx, reporter, ctx.frames[fx]);
        }
        if (coverage) {
            checkTargetChannelsMappedFrame(ctx, reporter, ctx.frames[fx]);
        }
    }
    if (ctx.config.selects(IssueType::Uniqueness) && reporter.keepWalking() && ctx.meshPayloads().repeated) {
        reportMeshEntryRepeats(ctx, reporter);
    }
}

}  // namespace validation

}  // namespace dna3algo
