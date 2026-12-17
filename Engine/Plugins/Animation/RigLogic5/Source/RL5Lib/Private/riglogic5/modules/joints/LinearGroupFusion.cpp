// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/JointsSource.h"

#include "riglogic5/types/JointAttributes.h"
#include "riglogic5/utils/BitCount.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace rl5 {

namespace {

constexpr std::size_t kBitsPerWord = 64ul;

// An id's type and ordinal, the low 48 bits of its `lo`: all ones is no id.
constexpr std::uint64_t kKeyMask = (PersistentId::kOrdinalMask << 16u) | PersistentId::kObjectTypeMask;
constexpr std::uint64_t kNoKey = ~std::uint64_t{};
static_assert((PersistentId{0u, kKeyMask}.ordinal() == std::numeric_limits<std::uint32_t>::max()) &&
                  (PersistentId{0u, kKeyMask}.objectType().value == std::numeric_limits<std::uint16_t>::max()),
              "a key holds every bit of an id's ordinal and type");
static_assert((PersistentId{0u, ~kKeyMask}.ordinal() == 0u) && (PersistentId{0u, ~kKeyMask}.objectType().value == 0u),
              "a key holds nothing else of them");
static_assert(kKeyMask != kNoKey, "a key leaves a bit clear, so no key is kNoKey");

constexpr std::size_t kFirstNumKeys = 16ul;

// A dense index per distinct id of one unit's Linear groups and one bit per index, `words` per set. An id is found by
// its type and ordinal in an open-addressed table of a power of two keys that doubles before it is half full: sized
// by the distinct ids handed (past kFirstNumKeys, fewer than four keys each), never by an ordinal, which a block's
// reference carries unvalidated. `indices` holds the dense index of every id `index` was handed, in the order
// handed: a list's ids are looked up once, and a slice of it stands for the list from then on. A measured exception to
// the tree's UnorderedMap, which raises rig46113e's compile from source from 89.1M to 116.7M instructions (callgrind).
struct IdBits {
    Vector<std::uint64_t> keys;
    // The dense index of the id at each key.
    Vector<std::uint32_t> denseAt;
    Vector<std::uint32_t> indices;
    std::size_t numIds;
    std::size_t words;
    // 64 less the bits of a key's position: a key's hash is the top bits of its Fibonacci product.
    unsigned shift;

    explicit IdBits(MemoryResource* memRes) :
        keys{kFirstNumKeys, kNoKey, memRes},
        denseAt{kFirstNumKeys, std::uint32_t{0u}, memRes},
        indices{memRes},
        numIds{0ul},
        words{0ul},
        shift{60u} {
    }

    // Where `key` is, else the free position it goes to.
    std::size_t keyPosition(std::uint64_t key) const {
        const std::size_t mask = keys.size() - 1ul;
        auto k = static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> shift);
        while ((keys[k] != key) && (keys[k] != kNoKey)) {
            k = (k + 1ul) & mask;
        }
        return k;
    }

    // Twice the keys, every id at its position among them.
    void grow() {
        Vector<std::uint64_t> held{2ul * keys.size(), kNoKey, keys.get_allocator()};
        Vector<std::uint32_t> heldDense{held.size(), std::uint32_t{0u}, denseAt.get_allocator()};
        held.swap(keys);
        heldDense.swap(denseAt);
        --shift;
        for (std::size_t k = 0ul; k < held.size(); ++k) {
            if (held[k] != kNoKey) {
                const std::size_t at = keyPosition(held[k]);
                keys[at] = held[k];
                denseAt[at] = heldDense[k];
            }
        }
    }

    // The dense index of `id`, the next one where `id` is new.
    std::uint32_t denseOf(PersistentId id) {
        const std::uint64_t key = id.lo & kKeyMask;
        std::size_t at = keyPosition(key);
        if (keys[at] == key) {
            return denseAt[at];
        }
        if (2ul * (numIds + 1ul) > keys.size()) {
            grow();
            at = keyPosition(key);
        }
        keys[at] = key;
        denseAt[at] = static_cast<std::uint32_t>(numIds++);
        return denseAt[at];
    }

    // Returns where the slice of `ids` starts in `indices`.
    std::size_t index(const Vector<PersistentId>& ids) {
        const std::size_t start = indices.size();
        for (const PersistentId id : ids) {
            indices.push_back(denseOf(id));
        }
        words = (numIds + kBitsPerWord - 1ul) / kBitsPerWord;
        return start;
    }

    void set(std::size_t start, std::size_t length, std::uint64_t* bits) const {
        for (std::size_t i = start; i < start + length; ++i) {
            const std::uint32_t at = indices[i];
            bits[at / kBitsPerWord] |= (std::uint64_t{1u} << (at % kBitsPerWord));
        }
    }
};

std::size_t unionSize(const std::uint64_t* a, const std::uint64_t* b, std::size_t words) {
    std::size_t numUnionBits = 0ul;
    for (std::size_t w = 0ul; w < words; ++w) {
        numUnionBits += numSetBits(a[w] | b[w]);
    }
    return numUnionBits;
}

bool disjoint(const std::uint64_t* a, const std::uint64_t* b, std::size_t words) {
    for (std::size_t w = 0ul; w < words; ++w) {
        if ((a[w] & b[w]) != 0u) {
            return false;
        }
    }
    return true;
}

constexpr double kInfinite = std::numeric_limits<double>::infinity();

// A joint's Euler rows convert as one quad per group they fall in (layOutStorage's rotationOf): the quads' rows.
// `eulerJoint` (not null) is all zeros on entry and on return.
std::size_t convertedRows(const JointGroupSource& group, const std::uint32_t* jointIndices, Vector<std::uint8_t>* eulerJoint) {
    std::size_t quadRows = 0ul;
    for (std::size_t r = 0ul; r < group.joints.size(); ++r) {
        std::uint8_t& converted = (*eulerJoint)[jointIndices[r]];
        if (isEulerFamily(group.attributes[r]) && (converted == 0u)) {
            converted = 1u;
            quadRows += 4ul;
        }
    }
    for (std::size_t r = 0ul; r < group.joints.size(); ++r) {
        (*eulerJoint)[jointIndices[r]] = 0u;
    }
    return quadRows;
}

// The Linear groups of one unit as clusters: a cluster is its head group's index, its first member, with its members
// chained after it through `next`; `last` is kNoSourceIndex at every group that heads none. `partner[i]` is the live
// head j > i that head i fuses with at the least zero share, the earliest of equal ones, and `least[i]` that share;
// kNoSourceIndex and infinite where no pair of i qualifies. A share is computed from its two heads when asked.
struct Clusters {
    IdBits columns;
    IdBits joints;
    // The Linear groups, as their numbering below counts them: the bits are sized by it.
    std::size_t numLinear;
    // Per Linear group: where its controls' slice starts; its joints' slices follow one another in group order.
    Vector<std::size_t> columnsAt;
    // Per group: its row of the id bits, kNoSourceIndex for a group that is not Linear: the bits have numLinear rows.
    Vector<std::size_t> bitRow;
    Vector<std::uint64_t> columnBits;
    Vector<std::uint64_t> jointBits;
    Vector<std::size_t> rows;
    // Per head: the distinct columns of its cluster.
    Vector<std::size_t> width;
    Vector<std::uint64_t> authored;
    // A quaternion rig's scratch holds a quad per converted joint beside the rows, and indexes as uint16 too.
    Vector<std::size_t> scratch;
    Vector<std::size_t> next;
    Vector<std::size_t> last;
    Vector<std::size_t> partner;
    Vector<double> least;

    Clusters(const Vector<JointGroupSource>& input, MemoryResource* memRes) :
        columns{memRes},
        joints{memRes},
        numLinear{0ul},
        columnsAt{input.size(), std::size_t{0u}, memRes},
        bitRow{input.size(), kNoSourceIndex, memRes},
        columnBits{memRes},
        jointBits{memRes},
        rows{input.size(), std::size_t{0u}, memRes},
        width{input.size(), std::size_t{0u}, memRes},
        authored{input.size(), std::uint64_t{0u}, memRes},
        scratch{input.size(), std::size_t{0u}, memRes},
        next{input.size(), kNoSourceIndex, memRes},
        last{input.size(), kNoSourceIndex, memRes},
        partner{input.size(), kNoSourceIndex, memRes},
        least{input.size(), kInfinite, memRes} {
        indexIds(input);
    }

    void indexIds(const Vector<JointGroupSource>& input) {
        std::size_t controlsLength = 0ul;
        std::size_t jointsLength = 0ul;
        for (const JointGroupSource& group : input) {
            if (group.kind == JointGroupKind::Linear) {
                controlsLength += group.controls.size();
                jointsLength += group.joints.size();
            }
        }
        columns.indices.reserve(controlsLength);
        joints.indices.reserve(jointsLength);
        for (std::size_t g = 0ul; g < input.size(); ++g) {
            if (input[g].kind == JointGroupKind::Linear) {
                bitRow[g] = numLinear++;
                columnsAt[g] = columns.index(input[g].controls);
                joints.index(input[g].joints);
            }
        }
    }

    // Every Linear group a cluster of its own; false, and nothing seeded, where the groups' bits outgrow a Vector.
    bool seed(const Vector<JointGroupSource>& input, bool quaternionRig, MemoryResource* memRes) {
        if (!productFits(numLinear, columns.words, columnBits.max_size()) ||
            !productFits(numLinear, joints.words, jointBits.max_size())) {
            return false;
        }
        columnBits.assign(numLinear * columns.words, std::uint64_t{0u});
        jointBits.assign(numLinear * joints.words, std::uint64_t{0u});
        Vector<std::uint8_t> eulerJoint{joints.numIds, std::uint8_t{0u}, memRes};
        std::size_t jointsAt = 0ul;
        for (std::size_t g = 0ul; g < input.size(); ++g) {
            const JointGroupSource& group = input[g];
            if (group.kind != JointGroupKind::Linear) {
                continue;
            }
            std::uint64_t* const groupColumns = columnBits.data() + bitRow[g] * columns.words;
            columns.set(columnsAt[g], group.controls.size(), groupColumns);
            joints.set(jointsAt, group.joints.size(), jointBits.data() + bitRow[g] * joints.words);
            width[g] = unionSize(groupColumns, groupColumns, columns.words);
            rows[g] = group.rows();
            authored[g] = rows[g];
            authored[g] *= group.controls.size();
            scratch[g] = rows[g];
            if (quaternionRig) {
                scratch[g] += convertedRows(group, joints.indices.data() + jointsAt, &eulerJoint);
            }
            jointsAt += group.joints.size();
            last[g] = g;
        }
        return true;
    }

    // The zero share heads i and j would fuse at, infinite where they cannot (a joint in common, the table ceiling, the
    // cap). Every refusal is the same infinite share, so the cheaper go first: the bound and the scratch ceiling ahead
    // of the joints' bits, those ahead of counting the column union.
    double shareOf(std::size_t i, std::size_t j) const {
        // The fused columns are no fewer than the wider head's, and the zero share grows with them: a pair over the
        // cap at that count is over it at its own, whose union is then not counted.
        std::uint64_t atLeast = rows[i] + rows[j];
        atLeast *= std::max(width[i], width[j]);
        const std::uint64_t authoredBoth = authored[i] + authored[j];
        if ((atLeast >= authoredBoth) && ((atLeast - authoredBoth) * 100u > atLeast * kFusedZeroSharePercent)) {
            return kInfinite;
        }
        if ((scratch[i] + scratch[j] > kTableCeiling) ||
            !disjoint(jointBits.data() + bitRow[i] * joints.words, jointBits.data() + bitRow[j] * joints.words, joints.words)) {
            return kInfinite;
        }
        const std::size_t fusedColumns = unionSize(columnBits.data() + bitRow[i] * columns.words,
                                                   columnBits.data() + bitRow[j] * columns.words,
                                                   columns.words);
        if (fusedColumns > kTableCeiling) {
            return kInfinite;
        }
        std::uint64_t total = rows[i] + rows[j];
        total *= fusedColumns;
        const std::uint64_t zeros = total - authoredBoth;
        // Two heads over no value have no share: refused here, so no comparison ever meets the NaN of 0 / 0.
        if ((total == 0u) || (zeros * 100u > total * kFusedZeroSharePercent)) {
            return kInfinite;
        }
        return static_cast<double>(zeros) / static_cast<double>(total);
    }

    void choosePartner(std::size_t i) {
        partner[i] = kNoSourceIndex;
        least[i] = kInfinite;
        for (std::size_t j = i + 1ul; j < last.size(); ++j) {
            if (last[j] == kNoSourceIndex) {
                continue;
            }
            const double share = shareOf(i, j);
            if (share < least[i]) {
                least[i] = share;
                partner[i] = j;
            }
        }
    }

    // The head of the pair that fuses next: the earliest head's partner among the least shares, the earliest pair of
    // the least share; kNoSourceIndex where no pair qualifies.
    std::size_t nextHead() const {
        std::size_t into = kNoSourceIndex;
        double atLeast = kInfinite;
        for (std::size_t i = 0ul; i < partner.size(); ++i) {
            if ((partner[i] != kNoSourceIndex) && (least[i] < atLeast)) {
                atLeast = least[i];
                into = i;
            }
        }
        return into;
    }

    void merge(std::size_t into, std::size_t from) {
        // A partner is set only on a live head and names a live head above it: else next[last[into]] writes past next.
        assert((into < from) && (last[into] != kNoSourceIndex) && (last[from] != kNoSourceIndex));
        for (std::size_t w = 0ul; w < columns.words; ++w) {
            columnBits[bitRow[into] * columns.words + w] |= columnBits[bitRow[from] * columns.words + w];
        }
        for (std::size_t w = 0ul; w < joints.words; ++w) {
            jointBits[bitRow[into] * joints.words + w] |= jointBits[bitRow[from] * joints.words + w];
        }
        width[into] = unionSize(columnBits.data() + bitRow[into] * columns.words,
                                columnBits.data() + bitRow[into] * columns.words,
                                columns.words);
        rows[into] += rows[from];
        authored[into] += authored[from];
        scratch[into] += scratch[from];
        next[last[into]] = from;
        last[into] = last[from];
        last[from] = kNoSourceIndex;
    }

    // After `from` fused into `into`: the partners of `into` and `from` change whole; an earlier head's changes where
    // it was one of them or where its share with `into` now leads; a head between them changes where it was `from`.
    void repairPartners(std::size_t into, std::size_t from) {
        partner[from] = kNoSourceIndex;
        least[from] = kInfinite;
        choosePartner(into);
        for (std::size_t k = 0ul; k < into; ++k) {
            if (last[k] == kNoSourceIndex) {
                continue;
            }
            if ((partner[k] == into) || (partner[k] == from)) {
                choosePartner(k);
                continue;
            }
            const double candidate = shareOf(into, k);
            if ((candidate < least[k]) || ((candidate == least[k]) && (candidate < kInfinite) && (into < partner[k]))) {
                least[k] = candidate;
                partner[k] = into;
            }
        }
        for (std::size_t k = into + 1ul; k < from; ++k) {
            if (partner[k] == from) {
                choosePartner(k);
            }
        }
    }

    // Fuses the pair nextHead names until none qualifies: returns the fusions.
    std::size_t fuseAll() {
        for (std::size_t i = 0ul; i < last.size(); ++i) {
            if (last[i] != kNoSourceIndex) {
                choosePartner(i);
            }
        }
        std::size_t fused = 0ul;
        for (std::size_t into = nextHead(); into != kNoSourceIndex; into = nextHead()) {
            const std::size_t from = partner[into];
            merge(into, from);
            repairPartners(into, from);
            ++fused;
        }
        return fused;
    }
};

// Writes a cluster of two or more members as one group: its columns in first appearance over the members, their rows
// one after another.
struct ClusterWriter {
    const Clusters& clusters;
    // The fused position of every distinct column, kNoSourceIndex outside the cluster being written.
    Vector<std::size_t> positionOf;
    Vector<std::size_t> position;

    ClusterWriter(const Clusters& clusters_, MemoryResource* memRes) :
        clusters(clusters_),
        positionOf{clusters_.columns.numIds, kNoSourceIndex, memRes},
        position{memRes} {
    }

    // `target` (not null) is an empty group.
    void write(const Vector<JointGroupSource>& input, std::size_t head, JointGroupSource* target) {
        target->kind = JointGroupKind::Linear;
        target->group = input[head].group;
        target->controls.reserve(clusters.width[head]);
        target->joints.reserve(clusters.rows[head]);
        target->attributes.reserve(clusters.rows[head]);
        std::size_t placesLength = 0ul;
        for (std::size_t m = head; m != kNoSourceIndex; m = clusters.next[m]) {
            placesLength += input[m].places.size();
        }
        target->places.reserve(placesLength);
        for (std::size_t m = head; m != kNoSourceIndex; m = clusters.next[m]) {
            append(input[m], m, target);
        }
        for (std::size_t m = head; m != kNoSourceIndex; m = clusters.next[m]) {
            const std::uint32_t* const columnIndices = clusters.columns.indices.data() + clusters.columnsAt[m];
            for (std::size_t c = 0ul; c < input[m].controls.size(); ++c) {
                positionOf[columnIndices[c]] = kNoSourceIndex;
            }
        }
    }

    void append(const JointGroupSource& member, std::size_t m, JointGroupSource* target) {
        const std::uint32_t* const columnIndices = clusters.columns.indices.data() + clusters.columnsAt[m];
        position.clear();
        for (std::size_t c = 0ul; c < member.controls.size(); ++c) {
            std::size_t& at = positionOf[columnIndices[c]];
            if (at == kNoSourceIndex) {
                at = target->controls.size();
                target->controls.push_back(member.controls[c]);
            }
            position.push_back(at);
        }
        target->joints.insert(target->joints.end(), member.joints.begin(), member.joints.end());
        target->attributes.insert(target->attributes.end(), member.attributes.begin(), member.attributes.end());
        target->appendPlaces(member, ConstArrayView<std::size_t>{position});
    }
};

}  // namespace

Result fuseLinearGroups(Vector<JointGroupSource>* groups, bool quaternionRig, MemoryResource* memRes) {
    Vector<JointGroupSource>& input = *groups;
    // Gated ahead of any allocation; the bits are sized by the Clusters' own numbering, never by this count.
    const auto numHanded = static_cast<std::size_t>(std::count_if(input.begin(), input.end(), [](const JointGroupSource& group) {
        return group.kind == JointGroupKind::Linear;
    }));
    if (numHanded > kMaxNumLinearGroups) {
        return Status::ModuleRefused;
    }
    Clusters clusters{input, memRes};
    if (!clusters.seed(input, quaternionRig, memRes)) {
        return Status::ModuleRefused;
    }
    const std::size_t fused = clusters.fuseAll();
    if (fused == 0ul) {
        return Status::Ok;
    }
    Vector<JointGroupSource> result{memRes};
    result.reserve(input.size() - fused);
    ClusterWriter writer{clusters, memRes};
    for (std::size_t g = 0ul; g < input.size(); ++g) {
        if ((input[g].kind == JointGroupKind::Linear) && (clusters.last[g] == kNoSourceIndex)) {
            continue;
        }
        if (clusters.next[g] == kNoSourceIndex) {
            result.push_back(std::move(input[g]));
            continue;
        }
        result.emplace_back(memRes);
        writer.write(input, g, &result.back());
    }
    input = std::move(result);
    return Status::Ok;
}

}  // namespace rl5
