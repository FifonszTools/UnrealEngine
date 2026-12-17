// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Fragment-level helpers shared by the dna3algo operations, plus the
// allocator-aware container vocabulary: every internal container routes
// through the caller's MemoryResource (nullptr = pma default).

#include "dna3algo/Types.h"
#include "dna3algo/Validation.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Introspect.h>
#include <dna3/LODSets.h>
#include <dna3/Types.h>
#include <dna3/views/Descriptor.h>
#include <dna3/views/Joints.h>

#include <n2io/Image.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>
#include <n2io/Unit.h>

#include <arrayview/ArrayView.h>

#include <tdm/Ang.h>
#include <tdm/BasisMap.h>
#include <tdm/CoordSys.h>
#include <tdm/Types.h>
#include <tdm/Vec.h>

#include <pma/PolyAllocator.h>
#include <pma/ScopedPtr.h>
#include <pma/TypeDefs.h>

#include <trio/streams/MemoryStream.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {
namespace impl {

// An enumerating walk's delivery so far: the findings delivered, whether
// the enumerator stopped it, whether a unit it evaluates was not resident,
// the refusal its read ended with - one that counts what it delivered.
struct Delivery {
    n2io::SizeType delivered = 0;
    bool stopped = false;
    bool incomplete = false;
    Status refusal = Status::Ok;

    Result verdict() const {
        return Result{refusal != Status::Ok ? refusal
                      : stopped             ? Status::Cancelled
                      : incomplete          ? Status::Incomplete
                                            : Status::Ok,
                      delivered};
    }
};

// Partition-scoped byte snapshot of the LOGICAL fragment: a zero-copy
// fragment sharing an aggregate backing captures just its own partition
// (Verbatim save), so the snapshot always loads as ONE Fragment. Verbatim
// is side-effect-free on the source, so capture-then-refuse stays
// byte-neutral for clean and dirty targets alike.
using SnapshotStream = pma::ScopedPtr<trio::MemoryStream>;

inline SnapshotStream captureSnapshot(const dna3::Fragment& fragment, dna3::MemoryResource* memRes) {
    auto stream = pma::makeScoped<trio::MemoryStream>(memRes);
    if (fragment.save(stream.get(), dna3::SavePolicy::Verbatim).status != dna3::Status::Ok) {
        return SnapshotStream{};
    }
    stream->seek(0);
    return stream;
}

// False when the restore itself failed - the target is EMPTY then (load's
// failure mode).
inline bool restoreSnapshot(dna3::Fragment* fragment, SnapshotStream& snapshot) {
    snapshot->seek(0);
    return fragment->load(snapshot.get()).supported();
}

// Two cell paths address the same entry of one spine.
inline bool sameSubscripts(const dna3::PathSubscripts& a, const dna3::PathSubscripts& b) {
    if (a.length != b.length) {
        return false;
    }
    for (n2io::LengthType i = 0; i < a.length; ++i) {
        if (a.at[i] != b.at[i]) {
            return false;
        }
    }
    return true;
}

// Custom-hasher variants of pma::UnorderedMap / UnorderedSet: those fix
// std::hash, which does not cover allocator-aware string keys.
template<typename K, typename V, typename THash>
using Map = std::unordered_map<K, V, THash, std::equal_to<K>, pma::PolyAllocator<std::pair<const K, V>>>;

template<typename K, typename THash>
using Set = std::unordered_set<K, THash, std::equal_to<K>, pma::PolyAllocator<K>>;

// In-memory composite keys only, never wire. The parts combine through a
// golden-ratio seed mix; XOR-folding them would keep the structure the ids
// share (one fragment, one type, consecutive ordinals) in the low bits a
// power-of-two bucket count reads.
std::size_t combineHash(std::size_t seed, std::size_t value);

// An Error of `code` at unit `unitId` naming `field`, every other cell empty.
Issue makeIssue(IssueCode code, n2io::UnitId unitId, const char* field);

// Emplace into these maps with lvalue arguments: a scoped_allocator_adaptor
// that copies the piecewise tuple cannot copy a tuple holding an rvalue
// reference.
template<typename TContainer>
TContainer makeHashed(const pma::PolyAllocator<char>& alloc) {
    return TContainer{0u,
                      typename TContainer::hasher{},
                      typename TContainer::key_equal{},
                      typename TContainer::allocator_type{alloc}};
}

template<typename T>
pma::Vector<T> makeVec(const pma::PolyAllocator<char>& alloc) {
    return pma::Vector<T>{typename pma::Vector<T>::allocator_type{alloc}};
}

// The end of a chain.
constexpr std::uint32_t kNoWriter = ~std::uint32_t{0u};

// Whether a scope needs a writer, asked only once a pair of writers turns on
// it and remembered from then on.
enum class Need : std::uint8_t {
    Unasked,
    Needed,
    Unneeded,
};

// The writers of each location: the first inline in the location's
// Writers, every later one chained, latest first, through one array, so a
// fragment where no location has a second writer chains nothing. A writer
// that does not meet itself meets no writer: its caller neither walks nor
// chains it. Each link names once more the latest earlier one not known to
// be unneeded when it is chained, so a writer the scope does not need visits
// those and the first alone: a pair of two writers the scope needs neither
// of names no object the funnel passes. A writer's need is
// asked where it meets an earlier writer not known to be needed, and an
// earlier writer's where an unneeded one meets it: a writer that meets none
// is asked nothing, and none is asked twice.
template<typename T>
struct WriterChains {
    struct Link {
        T writer;
        std::uint32_t next;
        std::uint32_t nextNeeded;
        Need need;
    };

    struct Writers {
        T first;
        std::uint32_t later;
    };

    explicit WriterChains(const pma::PolyAllocator<char>& alloc) :
        links{makeVec<Link>(alloc)} {
    }

    static Writers start(const T& writer) {
        return Writers{writer, kNoWriter};
    }

    const T& latest(const Writers& writers) const {
        return writers.later == kNoWriter ? writers.first : links[writers.later].writer;
    }

    // `visit(earlier)` for each of `writers` `writer` meets, latest first,
    // the needed ones and the first alone where `writer` is not needed,
    // until a visit returns false; `needed(w)` asks the scope. Returns the
    // need of `writer` as far as the walk asked it.
    template<typename TMeets, typename TNeeded, typename TVisit>
    Need visitMet(const Writers& writers, const T& writer, TMeets meets, TNeeded needed, TVisit visit) {
        Need own = Need::Unasked;
        for (std::uint32_t w = writers.later; w != kNoWriter; w = own == Need::Unneeded ? links[w].nextNeeded : links[w].next) {
            Link& earlier = links[w];
            if (!meets(earlier.writer, writer)) {
                continue;
            }
            if (earlier.need != Need::Needed && own == Need::Unasked) {
                own = needed(writer) ? Need::Needed : Need::Unneeded;
            }
            if (own == Need::Unneeded && earlier.need == Need::Unasked) {
                earlier.need = needed(earlier.writer) ? Need::Needed : Need::Unneeded;
            }
            if ((own != Need::Unneeded || earlier.need == Need::Needed) && !visit(earlier.writer)) {
                return own;
            }
        }
        if (meets(writers.first, writer)) {
            N2IO_UNUSED(visit(writers.first));
        }
        return own;
    }

    // `writer` of need `need` recorded after `*writers`.
    void record(Writers* writers, const T& writer, Need need) {
        const std::uint32_t later = writers->later;
        const std::uint32_t laterNeeded =
            later == kNoWriter || links[later].need != Need::Unneeded ? later : links[later].nextNeeded;
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto at = static_cast<std::uint32_t>(links.size());
        N2IO_IGNORE_USELESS_CAST_POP
        links.push_back(Link{writer, later, laterNeeded, need});
        writers->later = at;
    }

    pma::Vector<Link> links;
};

inline pma::String<char> makeString(const pma::PolyAllocator<char>& alloc) {
    return pma::String<char>{alloc};
}

// tdm's unmatched sequence and sign values fall through to silent defaults,
// so a rotation convention is checked closed-domain BEFORE any conversion,
// commit or descriptor publication reads it.
inline bool rotationSignsKnown(const tdm::rot_sign& signs) {
    const auto directionKnown = [](tdm::rot_dir d) { return d == tdm::rot_dir::negative || d == tdm::rot_dir::positive; };
    return directionKnown(signs.x) && directionKnown(signs.y) && directionKnown(signs.z);
}

inline bool rotationConventionKnown(tdm::rot_seq sequence, const tdm::rot_sign& signs) {
    return tdm::rot_seq_valid(sequence) && rotationSignsKnown(signs);
}

inline bool faceWindingKnown(dna3::FaceWinding winding) {
    return winding == dna3::FaceWinding::Invalid || winding == dna3::FaceWinding::CCW || winding == dna3::FaceWinding::CW;
}

// The measure domains, closed: a measure's scale to its domain's reference
// (centimetres / degrees), false for every other byte value.
inline bool translationScale(dna3::TranslationMeasure measure, float& toCM) {
    switch (measure) {
    case dna3::TranslationMeasure::CM:
        toCM = 1.0f;
        return true;
    case dna3::TranslationMeasure::M:
        toCM = 100.0f;
        return true;
    case dna3::TranslationMeasure::Invalid:
        return false;
    }
    return false;
}

inline bool rotationScale(dna3::RotationMeasure measure, float& toDegrees) {
    switch (measure) {
    case dna3::RotationMeasure::Degree:
        toDegrees = 1.0f;
        return true;
    case dna3::RotationMeasure::Radian:
        toDegrees = tdm::degrees(1.0f);
        return true;
    case dna3::RotationMeasure::Invalid:
        return false;
    }
    return false;
}

inline bool translationMeasureKnown(dna3::TranslationMeasure measure) {
    float toCM = 0.0f;
    return translationScale(measure, toCM);
}

// A Euler triple is readable only under a known measure: the angle helpers
// read any other value as degrees.
inline bool rotationMeasureKnown(dna3::RotationMeasure measure) {
    float toDegrees = 0.0f;
    return rotationScale(measure, toDegrees);
}

inline bool rotationConventionKnown(dna3::RotationMeasure measure, tdm::rot_seq sequence, const tdm::rot_sign& signs) {
    return rotationMeasureKnown(measure) && rotationConventionKnown(sequence, signs);
}

// The zero-initialized value of a convention field: unauthored,
// indistinguishable from an authored copy.
inline bool conventionUnauthored(const tdm::coord_sys& system) {
    return system == tdm::coord_sys{};
}

inline bool conventionUnauthored(dna3::TranslationMeasure measure) {
    return measure == dna3::TranslationMeasure::Invalid;
}

inline bool conventionUnauthored(dna3::RotationMeasure measure) {
    return measure == dna3::RotationMeasure::Invalid;
}

inline bool conventionUnauthored(const tdm::rot_sign& signs) {
    return signs == tdm::rot_sign{};
}

inline bool conventionUnauthored(dna3::FaceWinding winding) {
    return winding == dna3::FaceWinding::Invalid;
}

// A fragment's Euler convention as its Descriptor states it.
struct RotationConvention {
    dna3::RotationMeasure unit;
    tdm::rot_seq sequence;
    tdm::rot_sign signs;
    bool known;  // unit authored, sequence and signs closed-domain values
};

inline RotationConvention rotationConventionOf(const dna3::Fragment& fragment) {
    const auto descriptor = fragment.descriptor();
    const auto unit = descriptor.rotationMeasure();
    const auto sequence = descriptor.rotationSequence();
    const auto signs = descriptor.rotationSigns();
    return RotationConvention{unit, sequence, signs, rotationConventionKnown(unit, sequence, signs)};
}

inline bool isMutable(const dna3::Fragment& fragment) {
    return (fragment.traits() & n2io::traits::Mutable) != 0u;
}

// The tag a stored record's slot resolves to: the stored tag, or the slot's
// default when Invalid - `familyX` + slot, the canonical-order component
// (callers pass the Euler family for a rotation record), a rotation
// record's fourth slot staying Invalid (unused by a Euler record).
inline dna3::JointAttribute slotTag(dna3::JointAttribute tag, dna3::JointAttribute familyX, std::uint32_t slot) {
    if (tag != dna3::JointAttribute::Invalid || slot >= 3u) {
        return tag;
    }
    return static_cast<dna3::JointAttribute>(static_cast<std::uint32_t>(familyX) + slot);
}

// Every LOD: the span a Singleton unit's entries are active at.
constexpr dna3::LODRange kEveryLOD{0u, std::numeric_limits<std::uint32_t>::max()};

inline bool anyLOD(const dna3::LODSet& set) {
    return set.span.first <= set.span.last;
}

inline bool everyLOD(const dna3::LODSet& set) {
    return set.span.first == kEveryLOD.first && set.span.last == kEveryLOD.last && set.gaps.size() == 0u;
}

// THE one place dna3algo says at which LODs a unit is active: the set of
// the unit `unit` of a table `partitioned` or not, held or not - every LOD
// a Singleton's, its chunk's set a Partitioned one's, so none past
// `lodSpans` and none where `sets` states nothing. dna3::kNoLOD where the
// chunk's gaps cannot be read.
inline dna3::LODSet lodSetOf(const dna3::LODSets& sets, bool partitioned, n2io::UnitId unit) {
    dna3::LODSet set{kEveryLOD, {}};
    if (partitioned) {
        N2IO_UNUSED(sets.setOf(unit, &set));
    }
    return set;
}

inline bool descriptorHeldUnloaded(const dna3::Fragment& fragment) {
    const n2io::Unit descriptor = fragment.unit(dna3::units::descriptor, 0u);
    return descriptor && descriptor.status() != n2io::UnitStatus::Ready;
}

// Whether `*sets`, read from `fragment`'s descriptor, leave every
// Partitioned unit's LODs unknown: they state none and the descriptor is
// held and not loaded. Sets stating some were read from a loaded one. The
// unit may land between the first read and this one: ahead of false `*sets`
// is read again, so a call reads what the descriptor held once loaded.
inline bool lodSetsUnfetched(const dna3::Fragment& fragment, dna3::LODSets* sets) {
    if (sets->numChunks() != 0u) {
        return false;
    }
    if (descriptorHeldUnloaded(fragment)) {
        return true;
    }
    *sets = dna3::LODSets{fragment.descriptor()};
    return false;
}

// Whether a unit of a type `types` names is held and not loaded, at any
// unit id: its views read empty, which would pass for a table holding nothing.
// One IndexTable pass.
bool unitsUnfetched(const dna3::Fragment& fragment, av::ConstArrayView<n2io::UnitType> types);

template<std::size_t N>
bool unitsUnfetched(const dna3::Fragment& fragment, const n2io::UnitType (&types)[N]) {
    return unitsUnfetched(fragment, av::ConstArrayView<n2io::UnitType>{types, N});
}

// The ranges a set stating some LOD holds, ascending and apart: the
// `gaps.size()` + 1 stretches its gaps leave of its span.
inline std::size_t numRanges(const dna3::LODSet& set) {
    return anyLOD(set) ? set.gaps.size() + 1u : 0u;
}

inline dna3::LODRange rangeOf(const dna3::LODSet& set, std::size_t k) {
    return dna3::LODRange{k == 0u ? set.span.first : set.gaps[k - 1u].last + 1u,
                          k == set.gaps.size() ? set.span.last : set.gaps[k].first - 1u};
}

// Whether the schemas `fragment` is read under declare `type` Partitioned;
// a type neither declares is Partitioned.
bool partitionedIn(const dna3::Fragment& fragment, n2io::UnitType type);

inline bool idLess(const n2io::PersistentId& a, const n2io::PersistentId& b) {
    return a.hi != b.hi ? a.hi < b.hi : a.lo < b.lo;
}

// An asset: its id under its database.
struct AssetKey {
    n2io::DatabaseId databaseId;
    n2io::AssetId assetId;

    bool operator==(const AssetKey& other) const {
        return databaseId == other.databaseId && assetId == other.assetId;
    }
};

inline AssetKey assetOf(const dna3::Fragment& f) {
    return AssetKey{f.databaseId(), f.assetId()};
}

inline bool sameDatabase(const dna3::Fragment& f, const AssetKey& asset) {
    return f.databaseId() == asset.databaseId;
}

// Whether `f` is a fragment of `asset`; its database is read only where
// the asset id matches.
inline bool sameAsset(const dna3::Fragment& f, const AssetKey& asset) {
    return f.assetId() == asset.assetId && sameDatabase(f, asset);
}

inline bool sameAsset(const dna3::Fragment& a, const dna3::Fragment& b) {
    return sameAsset(a, assetOf(b));
}

// Whether `cell`, a cell of a part column of the composition `composition`,
// names a member asset: a non-null part id of the composition's database.
// With the composing asset, the membership rule dna3algo::memberLodOf
// states, which its walks and CompositionFilter read.
inline bool namesMember(n2io::PersistentId composition, n2io::PersistentId cell) {
    return cell.databaseId() == composition.databaseId() && !(cell == n2io::PersistentId{});
}

// Whether a Partitioned table of the registry assigns `type`.
bool assignedOnAxis(n2io::ObjectType type);

// Whether the registry declares the unit type `type` Partitioned; true for
// a type it does not declare.
bool placedOnAxis(n2io::UnitType type);

// The verdict of the unfiltered keyed-table walk that answered `walked`
// into `delivery`: the table read's refusal, and incomplete when the walk
// skipped a keyed unit or a unit it skipped has landed since.
void checkKeyedWalk(const dna3::Fragment& fragment, const dna3::Result& walked, Delivery* delivery);

// True and `*lod` the lowest LOD `referrer` holds and `target` does not;
// false - `*lod` untouched - where `target` holds every LOD `referrer`
// does: in closed form over two spans, else one forward merge over the
// two sets' ranges.
inline bool lowestLODOutside(const dna3::LODSet& referrer, const dna3::LODSet& target, std::uint32_t* lod) {
    const dna3::LODRange r = referrer.span;
    const dna3::LODRange t = target.span;
    if (referrer.gaps.size() == 0u && target.gaps.size() == 0u) {
        if (r.first > r.last || (r.first >= t.first && r.last <= t.last)) {
            return false;
        }
        *lod = r.first < t.first || r.first > t.last ? r.first : t.last + 1u;
        return true;
    }
    const std::size_t numTargets = numRanges(target);
    std::size_t j = 0u;
    for (std::size_t i = 0u; i < numRanges(referrer); ++i) {
        const dna3::LODRange range = rangeOf(referrer, i);
        std::uint64_t candidate = range.first;
        while (candidate <= range.last) {
            while (j < numTargets && rangeOf(target, j).last < candidate) {
                ++j;
            }
            if (j == numTargets || candidate < rangeOf(target, j).first) {
                *lod = static_cast<std::uint32_t>(candidate);
                return true;
            }
            candidate = std::uint64_t{rangeOf(target, j).last} + 1u;
        }
    }
    return false;
}

// The lowest range of LODs `a` and `b` both hold, dna3::kNoLOD where they
// hold none: in closed form over two spans, else one forward merge over
// their ranges.
inline dna3::LODRange lowestCoActive(const dna3::LODSet& a, const dna3::LODSet& b) {
    if (a.gaps.size() == 0u && b.gaps.size() == 0u) {
        const std::uint32_t first = std::max(a.span.first, b.span.first);
        const std::uint32_t last = std::min(a.span.last, b.span.last);
        return first <= last ? dna3::LODRange{first, last} : dna3::kNoLOD;
    }
    const std::size_t numA = numRanges(a);
    const std::size_t numB = numRanges(b);
    std::size_t i = 0u;
    std::size_t j = 0u;
    while (i < numA && j < numB) {
        const dna3::LODRange x = rangeOf(a, i);
        const dna3::LODRange y = rangeOf(b, j);
        if (x.last < y.first) {
            ++i;
        } else if (y.last < x.first) {
            ++j;
        } else {
            return dna3::LODRange{std::max(x.first, y.first), std::min(x.last, y.last)};
        }
    }
    return dna3::kNoLOD;
}

inline bool coActive(const dna3::LODSet& a, const dna3::LODSet& b) {
    const dna3::LODRange shared = lowestCoActive(a, b);
    return shared.first <= shared.last;
}

// A slot past a tag column is unauthored: every tag Invalid, the canonical
// order.
inline dna3::JointAttribute3 tagsAt(n2io::Buffer<const dna3::JointAttribute3> tags, n2io::LengthType slot) {
    return slot < tags.length() ? tags[slot] : dna3::JointAttribute3{};
}

inline dna3::JointAttribute4 tagsAt(n2io::Buffer<const dna3::JointAttribute4> tags, n2io::LengthType slot) {
    return slot < tags.length() ? tags[slot] : dna3::JointAttribute4{};
}

// The attribute families of the storable tags, in JointAttribute order.
constexpr std::uint32_t kTranslationFamily = 0u;
constexpr std::uint32_t kEulerFamily = 1u;
constexpr std::uint32_t kQuaternionFamily = 2u;
constexpr std::uint32_t kScaleFamily = 3u;

inline std::uint32_t familyOf(dna3::JointAttribute attribute) {
    const auto value = static_cast<std::uint32_t>(attribute);
    if (value >= static_cast<std::uint32_t>(dna3::JointAttribute::ScaleX)) {
        return kScaleFamily;
    }
    if (value >= static_cast<std::uint32_t>(dna3::JointAttribute::QuaternionX)) {
        return kQuaternionFamily;
    }
    return value >= static_cast<std::uint32_t>(dna3::JointAttribute::EulerX) ? kEulerFamily : kTranslationFamily;
}

// The X tag rooting a family, and the tag bits (one per JointAttribute
// value) of the family.
inline dna3::JointAttribute familyX(std::uint32_t family) {
    return family == kScaleFamily        ? dna3::JointAttribute::ScaleX
           : family == kQuaternionFamily ? dna3::JointAttribute::QuaternionX
           : family == kEulerFamily      ? dna3::JointAttribute::EulerX
                                         : dna3::JointAttribute::TranslationX;
}

inline std::uint32_t familySlots(std::uint32_t family) {
    const auto x = static_cast<unsigned>(familyX(family));
    const unsigned span = family == kQuaternionFamily ? 4u : 3u;
    return ((1u << span) - 1u) << x;
}

// Whether `attribute` is a component of `family`: familyOf files a tag of
// no enumerator under the family beside it.
inline bool familyHolds(std::uint32_t family, dna3::JointAttribute attribute) {
    const auto value = static_cast<std::uint32_t>(attribute);
    return value < 32u && ((familySlots(family) >> value) & 1u) != 0u;
}

// Reader dispatch on a rotation record's tags (a joint's
// neutralRotationAttributes entry, a SplitJoint's rotationAttributes): the
// first slot's family - quaternion, or Euler (Invalid and the tags
// validation reports alike).
inline bool storesQuaternion(const dna3::JointAttribute4& tags) {
    return familyHolds(kQuaternionFamily, slotTag(tags.values[0], dna3::JointAttribute::EulerX, 0u));
}

inline bool storesQuaternion(n2io::Buffer<const dna3::JointAttribute4> tags, n2io::LengthType slot) {
    return storesQuaternion(tagsAt(tags, slot));
}

// A stored vector record in canonical component order (`familyX` + c at
// index c) and back; a slot whose tag names no component of the family
// (validation's finding) is dropped on the way in and left zero on the way
// out.
inline tdm::fvec3 decodeRecord(const tdm::fvec3& stored, const dna3::JointAttribute3& tags, dna3::JointAttribute familyX) {
    tdm::fvec3 canonical{};
    for (std::uint32_t k = 0; k < 3u; ++k) {
        const auto c = static_cast<std::uint32_t>(slotTag(tags.values[k], familyX, k)) - static_cast<std::uint32_t>(familyX);
        if (c < 3u) {
            canonical[static_cast<tdm::dim_t>(c)] = stored[static_cast<tdm::dim_t>(k)];
        }
    }
    return canonical;
}

inline tdm::fvec3 encodeRecord(const tdm::fvec3& canonical, const dna3::JointAttribute3& tags, dna3::JointAttribute familyX) {
    tdm::fvec3 stored{};
    for (std::uint32_t k = 0; k < 3u; ++k) {
        const auto c = static_cast<std::uint32_t>(slotTag(tags.values[k], familyX, k)) - static_cast<std::uint32_t>(familyX);
        if (c < 3u) {
            stored[static_cast<tdm::dim_t>(k)] = canonical[static_cast<tdm::dim_t>(c)];
        }
    }
    return stored;
}

// The first component and the span of a rotation record's family: the
// quaternion's four, or the Euler triple (its fourth canonical slot is the
// unused one).
inline dna3::JointAttribute rotationFamilyX(const dna3::JointAttribute4& tags) {
    return storesQuaternion(tags) ? dna3::JointAttribute::QuaternionX : dna3::JointAttribute::EulerX;
}

inline std::uint32_t rotationFamilySpan(dna3::JointAttribute familyX) {
    return familyX == dna3::JointAttribute::QuaternionX ? 4u : 3u;
}

// A rotation record in canonical order - Euler X, Y, Z with the unused
// slot's value fourth, or quaternion X, Y, Z, W - and back; a slot whose tag
// names no component of the record's family (validation's finding) is
// dropped on the way in and left zero on the way out.
inline tdm::fvec4 decodeRotation(const tdm::fvec4& stored, const dna3::JointAttribute4& tags) {
    const auto familyX = rotationFamilyX(tags);
    const auto span = rotationFamilySpan(familyX);
    tdm::fvec4 canonical{};
    for (std::uint32_t k = 0; k < 4u; ++k) {
        const auto tag = slotTag(tags.values[k], dna3::JointAttribute::EulerX, k);
        if (tag == dna3::JointAttribute::Invalid) {
            canonical[3] = stored[static_cast<tdm::dim_t>(k)];
            continue;
        }
        const auto c = static_cast<std::uint32_t>(tag) - static_cast<std::uint32_t>(familyX);
        if (c < span) {
            canonical[static_cast<tdm::dim_t>(c)] = stored[static_cast<tdm::dim_t>(k)];
        }
    }
    return canonical;
}

inline tdm::fvec4 encodeRotation(const tdm::fvec4& canonical, const dna3::JointAttribute4& tags) {
    const auto familyX = rotationFamilyX(tags);
    const auto span = rotationFamilySpan(familyX);
    tdm::fvec4 stored{};
    for (std::uint32_t k = 0; k < 4u; ++k) {
        const auto tag = slotTag(tags.values[k], dna3::JointAttribute::EulerX, k);
        if (tag == dna3::JointAttribute::Invalid) {
            stored[static_cast<tdm::dim_t>(k)] = canonical[3];
            continue;
        }
        const auto c = static_cast<std::uint32_t>(tag) - static_cast<std::uint32_t>(familyX);
        if (c < span) {
            stored[static_cast<tdm::dim_t>(k)] = canonical[static_cast<tdm::dim_t>(c)];
        }
    }
    return stored;
}

// Locate the joint-table slot that assigned `id` among the resident
// `chunkIds`; false when none does.
inline bool findJointSlot(const dna3::Fragment& fragment,
                          const pma::Vector<std::uint32_t>& chunkIds,
                          n2io::PersistentId id,
                          std::uint32_t& chunk,
                          n2io::LengthType& slot) {
    for (const auto candidate : chunkIds) {
        const auto ids = fragment.joints(candidate).ids();
        if (ids.has(id)) {
            chunk = candidate;
            slot = ids.slot(id);
            return true;
        }
    }
    return false;
}

// Distinct resident unit ids, ascending - the per-LOD chunk axis as it
// physically exists. Per-chunk sweeps iterate THIS list, never a dense axis
// up to the MAX id: that id is a loadable 4-byte field, so a dense sweep is
// an attacker-amplified iteration count (one crafted id buys billions of
// empty per-chunk sweeps), while this list is bounded by the fragment's
// unit count. A chunk with no unit has only empty views and contributes
// nothing to any walk. The metadata-unit exclusion mirrors unitIdSpan.
inline pma::Vector<std::uint32_t> chunkIds(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
    struct IdScan : n2io::Enumerator {
        pma::Vector<std::uint32_t>* ids;
        bool visit(n2io::Unit u) override {
            if (u.type() != dna3::units::fragmentMetadata) {
                ids->push_back(u.id());
            }
            return true;
        }
    };
    auto ids = makeVec<std::uint32_t>(alloc);
    IdScan scan;
    scan.ids = &ids;
    fragment.enumerate(&scan);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

}  // namespace impl
}  // namespace dna3algo
