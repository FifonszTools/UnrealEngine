// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationContext.h"

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/views/AnimatedMapMappings.h>
#include <dna3/views/AnimatedMaps.h>
#include <dna3/views/ExpressionPhaseMeshDeformations.h>
#include <dna3/views/ExternalObjects.h>
#include <dna3/views/MeshBlendShapeChannelMappings.h>
#include <dna3/views/MeshRegions.h>
#include <dna3/views/MixRegionSets.h>
#include <dna3/views/MixRegions.h>
#include <dna3/views/SkinTransferMappingProxy.h>
#include <dna3/views/SkinTransferProxy.h>
#include <dna3/views/SkinTransfers.h>
#include <dna3/views/SplitMapMaskProxy.h>
#include <dna3/views/SplitMapMasks.h>

#include <n2io/Buffer.h>
#include <n2io/Hash.h>
#include <n2io/Introspect.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

// Empty when not authored: the convention checks only validate named objects.
pma::String<char> nameAt(n2io::Buffer<n2io::Buffer<const char>> names, LengthType ord, const pma::PolyAllocator<char>& alloc) {
    auto result = impl::makeString(alloc);
    if (ord >= names.length()) {
        return result;
    }
    const auto name = names[ord];
    const auto length = name.length();
    N2IO_IGNORE_USELESS_CAST_PUSH
    result.reserve(static_cast<std::size_t>(length));
    N2IO_IGNORE_USELESS_CAST_POP
    for (LengthType i = 0; i < length; ++i) {
        result.push_back(name[i]);
    }
    return result;
}

// Every resident row in unit and slot order: a map's first row claims its
// unit, every row of the map in a later unit reports; further rows in the
// claiming unit are the map's band.
void checkAnimatedMapWritersFrame(Reporter& reporter, const Frame& frame, std::uint32_t frameIndex, PidMap& writerOf) {
    const dna3::Fragment& f = *frame.fragment;
    writerOf.clear();
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        const auto rows = f.animatedMapMappings(chunk).mappings();
        const auto length = rows.length();
        for (LengthType r = 0; r < length && reporter.keepWalking(); ++r) {
            const auto map = rows[r].animatedMapId;
            if (isNull(map)) {
                continue;
            }
            const ObjectSlot slot{frameIndex, chunk, r};
            const auto claim = writerOf.emplace(map, slot);
            if (claim.second) {
                continue;
            }
            const ObjectSlot& first = claim.first->second;
            if (first.unitId == chunk) {
                continue;
            }
            Issue issue = makeIssue(IssueCode::AnimatedMapOutputDuplicate, chunk, "animatedMapMappings.animatedMapId");
            issue.object = map;
            issue.reference = f.animatedMapMappings(first.unitId).mappings()[first.ordinal].controlId;
            issue.index = r;
            issue.subIndex = first.unitId;
            reporter.report(issue);
        }
    }
}

}  // namespace

void checkAnimatedMapWriters(const Context& ctx, Reporter& reporter) {
    auto writerOf = impl::makeHashed<PidMap>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        checkAnimatedMapWritersFrame(reporter, ctx.frames[fx], static_cast<std::uint32_t>(fx), writerOf);
    }
}

namespace {

using NameMap = impl::Map<pma::String<char>, PersistentId, StringHash>;

void scanNames(Reporter& reporter,
               const n2io::KeyTableMetadata& metadata,
               n2io::Buffer<const n2io::PersistentId> ids,
               n2io::Buffer<n2io::Buffer<const char>> names,
               std::uint32_t chunk,
               NameMap& seen,
               const pma::PolyAllocator<char>& alloc) {
    const auto length = names.length();
    for (LengthType i = 0; i < length && reporter.keepWalking(); ++i) {
        auto name = nameAt(names, i, alloc);
        if (name.empty()) {
            continue;
        }
        // The name a slot holding no id retains names no object.
        const auto id = idAt(ids, i);
        if (isNull(id)) {
            continue;
        }
        const auto inserted = seen.emplace(name, id);
        if (!inserted.second) {
            Issue issue = makeIssue(IssueCode::DuplicateName, chunk, metadata.table);
            issue.severity = Severity::Warning;
            issue.object = id;
            issue.reference = inserted.first->second;
            issue.index = i;
            reporter.report(issue);
        }
    }
}

}  // namespace

void checkDuplicateNames(const Context& ctx, Reporter& reporter) {
    auto seenByKind = impl::makeHashed<pma::UnorderedMap<std::uint16_t, NameMap>>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        auto visit = [&](const n2io::KeyTableMetadata& metadata,
                         n2io::Buffer<const n2io::PersistentId> ids,
                         n2io::Buffer<n2io::Buffer<const char>> names,
                         n2io::KeyColumns /*references*/) -> bool {
            if (names.length() != 0u && metadata.nameUniqueness == n2io::NameUniqueness::PerObjectType) {
                auto kindIt = seenByKind.find(metadata.assigns.value);
                if (kindIt == seenByKind.end()) {
                    const auto fresh = impl::makeHashed<NameMap>(ctx.alloc);
                    kindIt = seenByKind.emplace(metadata.assigns.value, fresh).first;
                }
                scanNames(reporter, metadata, ids, names, metadata.partitioned ? metadata.unitId : 0u, kindIt->second, ctx.alloc);
            }
            return reporter.keepWalking();
        };
        N2IO_UNUSED(impl::forEachKeyTable(f, visit));
    }
}

// Per fragment: the table is its singleton.
void checkExternalObjects(const Context& ctx, Reporter& reporter) {
    const bool values = ctx.config.selects(IssueType::Values);
    using Objects = dna3::ExternalObjects<dna3::ReadOnly>;
    struct ObjectColumns {
        n2io::Buffer<const PersistentId> ids;
        n2io::Buffer<n2io::Buffer<const char>> types;
        n2io::Buffer<n2io::Buffer<const char>> keys;
    };
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        checkKeyedEntries(
            ctx,
            reporter,
            fx,
            fx + 1u,
            dna3::units::externalObjectIdTable,
            IssueCode::ExternalObjectKeyDuplicate,
            "keys",
            [](const dna3::Fragment& f) { return f.externalObjects(); },
            [](const Objects& objects) { return ObjectColumns{objects.ids(), objects.types(), objects.keys()}; },
            [&](const ObjectColumns& objects, LengthType i, pma::String<char>& key) {
                pairKey(impl::rowOf(objects.types, i), impl::rowOf(objects.keys, i), key);
                return true;
            },
            [&](const dna3::Fragment&, const ObjectColumns& objects, LengthType i) {
                if (values && impl::rowOf(objects.keys, i).length() == 0u) {
                    Issue issue = makeIssue(IssueCode::ExternalObjectKeyEmpty, 0u, "keys");
                    issue.object = objects.ids[i];
                    issue.index = i;
                    reporter.report(issue);
                }
            });
    }
}

namespace {

struct PairKey {
    PersistentId first;
    PersistentId second;

    bool operator==(const PairKey& other) const {
        return first == other.first && second == other.second;
    }
};

struct PairKeyHash {
    std::size_t operator()(const PairKey& key) const {
        const std::hash<PersistentId> hashId;
        return combineHash(hashId(key.first), hashId(key.second));
    }
};

// The slot that first carried each id pair.
using PairSlots = impl::Map<PairKey, ObjectSlot, PairKeyHash>;

// The slot that first carried (`first`, `second`), or nullptr when `slot`
// is it, which it records.
const ObjectSlot* pairSeen(PairSlots& pairs, PersistentId first, PersistentId second, const ObjectSlot& slot) {
    const PairKey key{first, second};
    const auto seen = pairs.emplace(key, slot);
    return seen.second ? nullptr : &seen.first->second;
}

// An interval endpoint as the evaluator compares it: by value, so the two
// zeros are one; a NaN, which holds no input, by its bits.
std::uint32_t endpointBitsOf(float value) {
    const float compared = value == 0.0f ? 0.0f : value;
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &compared, sizeof(bits));
    return bits;
}

// What one activation row writes: the (map, control) pair over the input
// interval.
struct ActivationKey {
    PersistentId map;
    PersistentId control;
    std::uint32_t fromBits;
    std::uint32_t toBits;

    bool operator==(const ActivationKey& other) const {
        return map == other.map && control == other.control && fromBits == other.fromBits && toBits == other.toBits;
    }
};

struct ActivationKeyHash {
    std::size_t operator()(const ActivationKey& key) const {
        const std::hash<PersistentId> hashId;
        return combineHash(combineHash(combineHash(hashId(key.map), hashId(key.control)), key.fromBits), key.toBits);
    }
};

// The slot that first carried each activation key within one unit.
using ActivationSlots = impl::Map<ActivationKey, LengthType, ActivationKeyHash>;

bool deformationTypeKnown(dna3::DeformationType type) {
    return type == dna3::DeformationType::JointsOnly || type == dna3::DeformationType::BlendShapesOnly ||
           type == dna3::DeformationType::JointsAndBlendShapes;
}

void checkSkinTransfersFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    auto targets = impl::makeHashed<PidSet>(ctx.alloc);
    for (const auto chunk : frame.chunkIds) {
        if (!unitAdmitted(ctx, frame, dna3::units::skinTransfer, chunk)) {
            continue;
        }
        const auto transfers = f.skinTransfers(chunk).transfers();
        const auto length = transfers.length();
        for (LengthType t = 0; t < length && reporter.keepWalking(); ++t) {
            const auto transfer = transfers[t];
            const PersistentId mesh = transfer.meshId();
            if (!objectAdmitted(ctx, mesh)) {
                continue;
            }
            targets.clear();
            const auto mappings = transfer.mappings();
            const auto numMappings = mappings.length();
            for (LengthType m = 0; m < numMappings && reporter.keepWalking(); ++m) {
                const PersistentId target = mappings[m].targetJointId();
                if (!isNull(target) && !targets.insert(target).second) {
                    reportRecord(reporter, IssueCode::SkinTransferMappingDuplicate, chunk, "targetJointId", mesh, target, t, m);
                }
            }
        }
    }
}

// Every resident unit's bound channels are registered whatever the scope
// says: either map of a pair may be the one the scope names. A half-bound
// map binds nothing here.
void checkAnimatedMapChannelsFrame(const Context& ctx, Reporter& reporter, const Frame& frame, std::uint32_t frameIndex) {
    const dna3::Fragment& f = *frame.fragment;
    auto bindings = impl::makeHashed<PairSlots>(ctx.alloc);
    for (const auto chunk : frame.chunkIds) {
        const auto maps = f.animatedMaps(chunk);
        const auto ids = maps.ids();
        const auto textures = maps.textureMapIds();
        const auto masks = maps.textureMaskIds();
        const auto length = ids.length();
        for (LengthType s = 0; s < length && reporter.keepWalking(); ++s) {
            const PersistentId texture = idAt(textures, s);
            const PersistentId mask = idAt(masks, s);
            if (isNull(ids[s]) || isNull(texture) || isNull(mask)) {
                continue;
            }
            const ObjectSlot* first = pairSeen(bindings, texture, mask, ObjectSlot{frameIndex, chunk, s});
            if (first == nullptr) {
                continue;
            }
            reportRecord(reporter,
                         IssueCode::AnimatedMapChannelDuplicate,
                         chunk,
                         "animatedMaps.textureMapIds",
                         ids[s],
                         idAt(f.animatedMaps(first->unitId).ids(), first->ordinal),
                         s,
                         first->unitId);
        }
    }
}

// The evaluator takes the first row of a (control, map) pair whose
// interval holds the input, so a pair's rows over distinct intervals are
// its band and a second row over the same interval never writes.
void checkAnimatedMapActivationsFrame(const Context& ctx, Reporter& reporter, const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    auto slots = impl::makeHashed<ActivationSlots>(ctx.alloc);
    for (const auto chunk : frame.chunkIds) {
        if (!unitAdmitted(ctx, frame, dna3::units::animatedMapMapping, chunk)) {
            continue;
        }
        slots.clear();
        const auto rows = f.animatedMapMappings(chunk).mappings();
        const auto length = rows.length();
        for (LengthType r = 0; r < length && reporter.keepWalking(); ++r) {
            const dna3::AnimatedMapMapping row = rows[r];
            if (isNull(row.controlId) || isNull(row.animatedMapId)) {
                continue;
            }
            const ActivationKey key{row.animatedMapId, row.controlId, endpointBitsOf(row.fromValue), endpointBitsOf(row.toValue)};
            const auto seen = slots.emplace(key, r);
            if (seen.second) {
                continue;
            }
            reportRecord(reporter,
                         IssueCode::AnimatedMapActivationDuplicate,
                         chunk,
                         "animatedMapMappings.animatedMapId",
                         row.animatedMapId,
                         row.controlId,
                         r,
                         seen.first->second);
        }
    }
}

void checkExpressionPhaseMeshDeformationsFrame(const Context& ctx,
                                               Reporter& reporter,
                                               const Frame& frame,
                                               std::uint32_t frameIndex) {
    const dna3::Fragment& f = *frame.fragment;
    const bool values = ctx.config.selects(IssueType::Values);
    const bool uniqueness = ctx.config.selects(IssueType::Uniqueness);
    auto pairs = impl::makeHashed<PairSlots>(ctx.alloc);
    for (const auto chunk : frame.chunkIds) {
        if (!unitAdmitted(ctx, frame, dna3::units::expressionPhaseMeshDeformation, chunk)) {
            continue;
        }
        pairs.clear();
        const auto deformations = f.expressionPhaseMeshDeformations(chunk).deformations();
        const auto length = deformations.length();
        for (LengthType d = 0; d < length && reporter.keepWalking(); ++d) {
            const dna3::ExpressionPhaseMeshDeformation entry = deformations[d];
            if (!objectAdmitted(ctx, entry.expressionPhaseId)) {
                continue;
            }
            if (values && !deformationTypeKnown(entry.deformationType)) {
                reportRecord(reporter,
                             IssueCode::ExpressionPhaseMeshDeformationTypeInvalid,
                             chunk,
                             "deformationType",
                             entry.expressionPhaseId,
                             entry.meshId,
                             d,
                             0u);
            }
            if (uniqueness && !isNull(entry.expressionPhaseId) && !isNull(entry.meshId) &&
                pairSeen(pairs, entry.expressionPhaseId, entry.meshId, ObjectSlot{frameIndex, chunk, d}) != nullptr) {
                reportRecord(reporter,
                             IssueCode::ExpressionPhaseMeshDeformationDuplicate,
                             chunk,
                             "meshId",
                             entry.expressionPhaseId,
                             entry.meshId,
                             d,
                             0u);
            }
        }
    }
}

void checkMeshBlendShapeChannelMappingsFrame(const Context& ctx,
                                             Reporter& reporter,
                                             const Frame& frame,
                                             std::uint32_t frameIndex) {
    const dna3::Fragment& f = *frame.fragment;
    auto pairs = impl::makeHashed<PairSlots>(ctx.alloc);
    for (const auto chunk : frame.chunkIds) {
        if (!unitAdmitted(ctx, frame, dna3::units::meshBlendShapeChannelMapping, chunk)) {
            continue;
        }
        pairs.clear();
        const auto mappings = f.meshBlendShapeChannelMappings(chunk).mappings();
        const auto length = mappings.length();
        for (LengthType m = 0; m < length && reporter.keepWalking(); ++m) {
            const dna3::MeshBlendShapeChannelMapping entry = mappings[m];
            if (!isNull(entry.meshId) && !isNull(entry.blendShapeChannelId) && objectAdmitted(ctx, entry.meshId) &&
                pairSeen(pairs, entry.meshId, entry.blendShapeChannelId, ObjectSlot{frameIndex, chunk, m}) != nullptr) {
                reportRecord(reporter,
                             IssueCode::MeshBlendShapeChannelMappingDuplicate,
                             chunk,
                             "blendShapeChannelId",
                             entry.meshId,
                             entry.blendShapeChannelId,
                             m,
                             0u);
            }
        }
    }
}

using PairSet = impl::Set<PairKey, PairKeyHash>;

// The (mesh, split map) pairs of the set's mask entries, by the chunk
// holding them; a chunk holding no mask entry has no key.
using ChunkMasks = impl::Map<std::uint32_t, PairSet, std::hash<std::uint32_t>>;

ChunkMasks collectChunkMasks(const Context& ctx) {
    auto out = impl::makeHashed<ChunkMasks>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        for (const auto chunk : ctx.frames[fx].chunkIds) {
            const auto masks = f.splitMapMasks(chunk).masks();
            const auto maskLength = masks.length();
            if (maskLength == 0u) {
                continue;
            }
            auto it = out.find(chunk);
            if (it == out.end()) {
                const auto fresh = impl::makeHashed<PairSet>(ctx.alloc);
                it = out.emplace(chunk, fresh).first;
            }
            for (LengthType m = 0; m < maskLength; ++m) {
                const auto mask = masks[m];
                it->second.insert(PairKey{mask.meshId(), mask.splitMapId()});
            }
        }
    }
    return out;
}

// Whether `chunk` of the set holds a mask entry and none of that chunk
// pairs `splitMap` with `mesh`. `census` is empty until the first call
// collects it.
bool maskAbsent(const Context& ctx,
                pma::Vector<ChunkMasks>& census,
                std::uint32_t chunk,
                PersistentId splitMap,
                PersistentId mesh) {
    if (census.empty()) {
        census.push_back(collectChunkMasks(ctx));
    }
    const auto masked = census.front().find(chunk);
    return masked != census.front().end() && masked->second.count(PairKey{mesh, splitMap}) == 0u;
}

// `id` is an object of `type` the set defines.
bool definedAs(const Context& ctx, PersistentId id, n2io::ObjectType type) {
    return id.objectType() == type && ctx.defined.count(id) != 0u;
}

void checkRegionsFrame(const Context& ctx, Reporter& reporter, const Frame& frame, pma::Vector<ChunkMasks>& chunkMasks) {
    const dna3::Fragment& f = *frame.fragment;
    const bool references = ctx.config.selects(IssueType::References);
    const bool coverage = ctx.config.selects(IssueType::Coverage);
    auto namedSets = impl::makeHashed<PidSet>(ctx.alloc);
    for (const auto chunk : frame.chunkIds) {
        if (references && unitAdmitted(ctx, frame, dna3::units::meshRegionIdTable, chunk)) {
            const auto regions = f.meshRegions(chunk);
            const auto ids = regions.ids();
            if (ids.length() != 0u) {
                const auto meshIds = regions.meshIds();
                const auto splitMapIds = regions.splitMapIds();
                // Read ahead of the mask census, which a part of an asset
                // never needs.
                const bool whole = holdsWholeAsset(ctx);
                forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType s) {
                    if (isNull(ids[s])) {
                        return;
                    }
                    const PersistentId mesh = idAt(meshIds, s);
                    if (isNull(mesh)) {
                        reportRecord(reporter, IssueCode::MeshRegionWithoutMesh, chunk, "meshIds", ids[s], PersistentId{}, s, 0u);
                        return;
                    }
                    const PersistentId splitMap = idAt(splitMapIds, s);
                    if (whole && definedAs(ctx, splitMap, dna3::objects::SplitMap) && definedAs(ctx, mesh, dna3::objects::Mesh) &&
                        maskAbsent(ctx, chunkMasks, chunk, splitMap, mesh)) {
                        reportRecord(reporter, IssueCode::MeshRegionMaskAbsent, chunk, "splitMapIds", ids[s], splitMap, s, 0u);
                    }
                });
            }
        }
        {
            // The set census is the fragment's whole: a set's unused
            // verdict reads every region of every chunk.
            const bool regionsChecked = references && unitAdmitted(ctx, frame, dna3::units::mixRegionIdTable, chunk);
            const auto regions = f.mixRegions(chunk);
            const auto ids = regions.ids();
            const auto mixRegionSetIds = regions.mixRegionSetIds();
            const bool walked = regionsChecked || coverage;
            const auto length = walked ? ids.length() : LengthType{0};
            for (LengthType s = 0; s < length && reporter.keepWalking(); ++s) {
                const PersistentId set = idAt(mixRegionSetIds, s);
                if (isNull(set)) {
                    if (!isNull(ids[s]) && regionsChecked && objectAdmitted(ctx, ids[s])) {
                        reportRecord(reporter,
                                     IssueCode::MixRegionWithoutSet,
                                     chunk,
                                     "mixRegionSetIds",
                                     ids[s],
                                     PersistentId{},
                                     s,
                                     0u);
                    }
                } else if (coverage && !isNull(ids[s])) {
                    // The cell a slot holding no id retains names no set.
                    namedSets.insert(set);
                }
            }
        }
    }
    if (coverage && unitAdmitted(ctx, frame, dna3::units::mixRegionSetIdTable, 0u)) {
        const auto sets = f.mixRegionSets().ids();
        forEachAdmittedSlot(ctx, reporter, sets, sets.length(), [&](LengthType s) {
            if (!isNull(sets[s]) && namedSets.count(sets[s]) == 0u) {
                Issue issue = makeIssue(IssueCode::MixRegionSetUnused, 0u, "mixRegionSetIds");
                issue.severity = Severity::Warning;
                issue.object = sets[s];
                issue.index = s;
                reporter.report(issue);
            }
        });
    }
}

}  // namespace

void checkRecords(const Context& ctx, Reporter& reporter) {
    const bool references = ctx.config.selects(IssueType::References);
    const bool identity = ctx.config.selects(IssueType::Identity);
    const bool values = ctx.config.selects(IssueType::Values);
    const bool uniqueness = ctx.config.selects(IssueType::Uniqueness);
    const bool coverage = ctx.config.selects(IssueType::Coverage);
    // Collected by the first mesh region that asks: a Context member would
    // be built and torn down by every validate, 257 instructions on a set
    // holding no region (measured).
    auto chunkMasks = impl::makeVec<ChunkMasks>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        if (identity) {
            checkAnimatedMapChannelsFrame(ctx, reporter, ctx.frames[fx], static_cast<std::uint32_t>(fx));
        }
        if (uniqueness) {
            checkSkinTransfersFrame(ctx, reporter, ctx.frames[fx]);
            checkAnimatedMapActivationsFrame(ctx, reporter, ctx.frames[fx]);
        }
        if (values || uniqueness) {
            checkExpressionPhaseMeshDeformationsFrame(ctx, reporter, ctx.frames[fx], static_cast<std::uint32_t>(fx));
        }
        if (uniqueness) {
            checkMeshBlendShapeChannelMappingsFrame(ctx, reporter, ctx.frames[fx], static_cast<std::uint32_t>(fx));
        }
        if (references || coverage) {
            checkRegionsFrame(ctx, reporter, ctx.frames[fx], chunkMasks);
        }
    }
}

}  // namespace validation

}  // namespace dna3algo
