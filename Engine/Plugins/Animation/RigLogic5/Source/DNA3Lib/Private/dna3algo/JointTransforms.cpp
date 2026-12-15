// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/JointTransforms.h"

#include "dna3algo/Angles.h"
#include "dna3algo/Common.h"

#include <dna3/Fragment.h>
#include <dna3/Views.h>

#include <n2io/Macros.h>

#include <pma/ScopedPtr.h>

#include <tdm/Computations.h>
#include <tdm/Quat.h>

#include <trio/streams/MemoryStream.h>

#include <cmath>
#include <cstring>

namespace dna3algo {

namespace {

using n2io::LengthType;
using n2io::PersistentId;

// The record over its largest magnitude: every component within [-1, 1],
// so neither a near-FLT_MAX nor a denormal record squares or multiplies
// past float's range; the all-zero record stays zero.
tdm::fvec4 reducedRecord(const tdm::fvec4& r) {
    float largest = 0.0f;
    for (tdm::dim_t c = 0; c < 4u; ++c) {
        largest = std::fmax(largest, std::fabs(r[c]));
    }
    return largest == 0.0f ? r : r / largest;
}

// The stored record as a unit quaternion - tdm's Euler form assumes unit
// length, so a drifted record is normalized over its reduced components (a
// 1e-25 or 1e20 record reads as the rotation it scales) and the all-zero
// (unauthored) record reads as the identity. False, with the identity, for
// a record with a non-finite component: it describes no rotation.
bool unitQuaternionOf(const tdm::fvec4& r, tdm::fquat& out) {
    out = tdm::fquat{};
    for (tdm::dim_t c = 0; c < 4u; ++c) {
        if (!std::isfinite(r[c])) {
            return false;
        }
    }
    const auto reduced = reducedRecord(r);
    if (reduced[0] == 0.0f && reduced[1] == 0.0f && reduced[2] == 0.0f && reduced[3] == 0.0f) {
        return true;
    }
    const tdm::fquat q{reduced[0], reduced[1], reduced[2], reduced[3]};
    out = q / tdm::length(q);
    return true;
}

// The wire rotation record as a rotation matrix: a quaternion directly, so
// the Descriptor's Euler convention is read for Euler storage only. False,
// with the identity, when the record is unreadable: a non-finite component,
// or a Euler triple under an unknown convention (tdm's unmatched sequence
// yields a zero matrix and a zero sign zeroes every angle).
bool rotationOf(const tdm::fvec4& r, bool quaternion, const impl::RotationConvention& conventions, tdm::fmat4& out) {
    if (quaternion) {
        tdm::fquat q;
        const bool readable = unitQuaternionOf(r, q);
        out = tdm::rotate(q);
        return readable;
    }
    if (!std::isfinite(r[0]) || !std::isfinite(r[1]) || !std::isfinite(r[2])) {
        out = tdm::fmat4::identity();
        return false;
    }
    if (r[0] == 0.0f && r[1] == 0.0f && r[2] == 0.0f) {
        out = tdm::fmat4::identity();  // under every convention
        return true;
    }
    if (!conventions.known) {
        out = tdm::fmat4::identity();
        return false;
    }
    out = tdm::rotate(impl::toRadians(tdm::fvec3{r[0], r[1], r[2]}, conventions.unit), conventions.sequence, conventions.signs);
    return true;
}

bool finiteRecord(const tdm::fvec3& record) {
    return std::isfinite(record[0]) && std::isfinite(record[1]) && std::isfinite(record[2]);
}

// Row-vector TRS: v * S * R * T scales, then rotates, then translates.
tdm::fmat4 composeLocal(const tdm::fvec3& t, const tdm::fmat4& r, const tdm::fvec3& s) {
    return tdm::scale(s) * r * tdm::translate(t);
}

struct WireTRS {
    tdm::fvec3 t;
    tdm::fvec4 r;
    tdm::fvec3 s;
};

// The rotation and scale records the target holds for a staged joint, the
// rotation decoded under the target's storage and conventions (`readable`
// false: it decodes to no rotation).
struct TargetRotation {
    tdm::fvec4 record;
    tdm::fmat3 matrix;
    bool readable;
    tdm::fvec3 scale;
};

// The target's S and R records compose the staged 3x3 block (row-vector:
// row i of R scaled by s_i), each row within `tolerance` of its own
// magnitude |s_i| - a large scale on one row must not loosen the others, a
// small one must not be swallowed by a unit floor; a zero stored scale row
// compares exactly.
bool composesBlock(const tdm::fmat3& block, const TargetRotation& held, float tolerance) {
    for (tdm::dim_t row = 0; row < 3u; ++row) {
        const float magnitude = std::fabs(held.scale[row]);
        for (tdm::dim_t col = 0; col < 3u; ++col) {
            if (!(std::fabs(block(row, col) - held.scale[row] * held.matrix(row, col)) <= tolerance * magnitude)) {
                return false;
            }
        }
    }
    return true;
}

// Unchanged within `tolerance`: the row renormalization of a decomposition
// leaves ~1e-7 residue on a directly set local, a world-derived local
// (setWorld, a KeepWorld re-anchor) recomposes through an inverse and lands
// ~1e-6 off the matrix it read; a deliberate rotation of 5e-6 rad clears
// the former.
bool sameRotation(const tdm::fmat3& a, const tdm::fmat3& b, float tolerance) {
    for (tdm::dim_t row = 0; row < 3u; ++row) {
        for (tdm::dim_t col = 0; col < 3u; ++col) {
            if (!(std::fabs(a(row, col) - b(row, col)) <= tolerance)) {
                return false;
            }
        }
    }
    return true;
}

constexpr float kDecomposeResidue = 1e-6f;
constexpr float kRecomposeResidue = 1e-5f;

// Finite, with the homogeneous component - row-vector convention: the last
// COLUMN - at [0 0 0 1]; anything else is a projection decomposition would
// silently drop. Tolerance, not equality: inverses and imported matrices
// carry rounding residue there.
constexpr float kAffineTolerance = 1e-5f;

bool finiteAffine(const tdm::fmat4& m) {
    for (tdm::dim_t row = 0; row < 4u; ++row) {
        for (tdm::dim_t col = 0; col < 4u; ++col) {
            if (!std::isfinite(m(row, col))) {
                return false;
            }
        }
    }
    return std::fabs(m(0, 3)) <= kAffineTolerance && std::fabs(m(1, 3)) <= kAffineTolerance &&
           std::fabs(m(2, 3)) <= kAffineTolerance && std::fabs(m(3, 3) - 1.0f) <= kAffineTolerance;
}

constexpr float kShearTolerance = 1e-4f;

// How much of the target's records a decomposition may keep: both S and R
// where they compose the staged block and R alone where it decodes to the
// staged rotation (Records); S alone, its signs included, where the block's
// rows over it are a rotation - a mirrored stored scale surviving a
// rotation the world can see - with R re-encoded (Scale); nothing (None).
enum class Hold : std::uint8_t {
    Records,
    Scale,
    None
};

// Inverse of composeLocal, encoding `r` for a quaternion- or Euler-stored
// joint. False when the matrix has no representable affine TRS -
// projective, non-finite, mirrored (det <= 0), collapsed, or sheared beyond
// tolerance - or the decomposed values have no finite wire encoding, or a
// Euler triple would have to be encoded under an unknown convention. Such a
// transform is refused, not approximated. When `held`, the target's own
// records, compose the staged block both S and R are kept verbatim - a
// mirrored or collapsed stored scale included, which no decomposition could
// recover; when R alone decodes to the staged rotation it is kept verbatim (its
// sign, its Euler branch: byte stability, since q and -q compose the same
// pose).
bool decomposeLocal(const tdm::fmat4& local,
                    const impl::RotationConvention& conventions,
                    bool quaternion,
                    const TargetRotation& held,
                    bool recomposed,
                    Hold hold,
                    WireTRS& out) {
    if (!finiteAffine(local)) {
        return false;
    }
    const tdm::fmat3 rs = local.submat<3, 3>(0u, 0u);
    out.t = tdm::fvec3{local(3, 0), local(3, 1), local(3, 2)};
    const float residue = recomposed ? kRecomposeResidue : kDecomposeResidue;
    // A non-finite stored scale is no record to keep: it composes no block.
    const bool storedScale =
        held.readable && std::isfinite(held.scale[0]) && std::isfinite(held.scale[1]) && std::isfinite(held.scale[2]);
    if (hold == Hold::Records && storedScale && composesBlock(rs, held, residue)) {
        out.s = held.scale;
        out.r = held.record;
        return std::isfinite(out.t[0]) && std::isfinite(out.t[1]) && std::isfinite(out.t[2]);
    }
    tdm::fmat3 rotation;
    bool signedScale =
        hold == Hold::Scale && storedScale && held.scale[0] != 0.0f && held.scale[1] != 0.0f && held.scale[2] != 0.0f;
    for (tdm::dim_t row = 0; signedScale && row < 3u; ++row) {
        rotation[row] = rs[row] / held.scale[row];
        const float length = rotation[row].length();
        signedScale = std::fabs(length - 1.0f) <= residue;
        rotation[row] = rotation[row] / length;
    }
    if (signedScale) {
        out.s = held.scale;
    }
    for (tdm::dim_t row = 0; !signedScale && row < 3u; ++row) {
        // Overflow/underflow-stable row norm: normalise by the largest
        // component before squaring (1e20 must not square to inf, 1e-25
        // not to zero).
        const float largest = std::fmax(std::fmax(std::fabs(rs(row, 0)), std::fabs(rs(row, 1))), std::fabs(rs(row, 2)));
        if (!(largest > 0.0f)) {
            return false;
        }
        const tdm::fvec3 reduced = rs[row] / largest;
        const float reducedLength = reduced.length();
        const float scale = largest * reducedLength;
        if (!(scale > 0.0f) || !std::isfinite(scale)) {
            return false;
        }
        out.s[row] = scale;
        rotation[row] = reduced / reducedLength;
    }
    // Orientation decided on the normalised rows: the raw determinant
    // overflows or underflows exactly where the raw norms do.
    if (!(tdm::determinant(rotation) > 0.0f)) {
        return false;
    }
    if (std::fabs(tdm::dot(rotation[0], rotation[1])) > kShearTolerance ||
        std::fabs(tdm::dot(rotation[0], rotation[2])) > kShearTolerance ||
        std::fabs(tdm::dot(rotation[1], rotation[2])) > kShearTolerance) {
        return false;
    }
    if (hold == Hold::Records && held.readable && sameRotation(rotation, held.matrix, residue)) {
        out.r = held.record;
    } else if (quaternion) {
        // tdm::mat2quat is unit to rounding for an orthonormal matrix: the shear
        // tolerance leaves its result off unit by up to that order, so the
        // record is normalized.
        auto q = tdm::mat2quat(rotation);
        q.normalize();
        out.r = tdm::fvec4{q.x, q.y, q.z, q.w};
    } else {
        if (!conventions.known) {
            return false;
        }
        const auto degrees =
            impl::fromRadians(tdm::mat2euler(rotation, conventions.sequence, conventions.signs), conventions.unit);
        out.r = tdm::fvec4{degrees[0], degrees[1], degrees[2], 0.0f};
    }
    for (tdm::dim_t i = 0; i < 3u; ++i) {
        if (!std::isfinite(out.t[i]) || !std::isfinite(out.r[i]) || !std::isfinite(out.s[i])) {
            return false;
        }
    }
    return !quaternion || std::isfinite(out.r[3]);  // a Euler record's W slot is unused
}

// The local the target's records compose once written, under its
// conventions: what a reread session composes.
tdm::fmat4 storedLocal(const WireTRS& values, const impl::RotationConvention& conventions, bool quaternion) {
    tdm::fmat4 rotation;
    rotationOf(values.r, quaternion, conventions, rotation);
    return composeLocal(values.t, rotation, values.s);
}

bool isZero(const tdm::fvec4& record) {
    return record[0] == 0.0f && record[1] == 0.0f && record[2] == 0.0f && record[3] == 0.0f;
}

tdm::fvec4 identityQuaternion() {
    return tdm::fvec4{0.0f, 0.0f, 0.0f, 1.0f};
}

// A joint slot's stored T/R/S records, read by their tags, as the local
// they compose; `trusted` false when a record was unreadable and its
// identity default composed instead.
struct ReadLocal {
    tdm::fmat4 local;
    bool trusted;
};

template<class Joints>
ReadLocal readLocal(const Joints& joints, LengthType slot, const impl::RotationConvention& conventions) {
    const auto positions = joints.neutralTranslations();
    const auto rotations = joints.neutralRotations();
    const auto scales = joints.neutralScales();
    const auto tags = impl::tagsAt(joints.neutralRotationAttributes(), slot);
    const bool quaternion = impl::storesQuaternion(tags);
    const auto storedT = slot < positions.length() ? impl::decodeRecord(positions[slot],
                                                                        impl::tagsAt(joints.neutralTranslationAttributes(), slot),
                                                                        dna3::JointAttribute::TranslationX)
                                                   : tdm::fvec3{};
    const auto r = slot < rotations.length() ? impl::decodeRotation(rotations[slot], tags)
                                             : (quaternion ? identityQuaternion() : tdm::fvec4{});
    const auto storedS =
        slot < scales.length()
            ? impl::decodeRecord(scales[slot], impl::tagsAt(joints.neutralScaleAttributes(), slot), dna3::JointAttribute::ScaleX)
            : tdm::fvec3{1.0f, 1.0f, 1.0f};
    const bool finiteT = finiteRecord(storedT);
    const bool finiteS = finiteRecord(storedS);
    const auto t = finiteT ? storedT : tdm::fvec3{};
    const auto s = finiteS ? storedS : tdm::fvec3{1.0f, 1.0f, 1.0f};
    tdm::fmat4 rotation;
    const bool trusted = rotationOf(r, quaternion, conventions, rotation) && finiteT && finiteS;
    return ReadLocal{composeLocal(t, rotation, s), trusted};
}

bool bitwiseEqual(const tdm::fmat4& a, const tdm::fmat4& b) {
    return std::memcmp(&a, &b, sizeof(tdm::fmat4)) == 0;
}

constexpr float kReproductionTolerance = 1e-4f;

// Whether `local`, computed to compose `world` over `parent`, does: finite
// and affine as commit requires (so no computed local is staged that commit
// must refuse), and local * parent within kReproductionTolerance of `world`
// - each linear row relative to its own largest element, each translation
// component relative to the larger of itself and the linear block's
// largest element, so a component float cannot place is refused even
// beside a far larger one. Bounds in the accept direction, so a NaN
// refuses.
bool reproduces(const tdm::fmat4& local, const tdm::fmat4& parent, const tdm::fmat4& world) {
    if (!finiteAffine(local)) {
        return false;
    }
    const auto recomposed = local * parent;
    float block = 0.0f;
    for (tdm::dim_t row = 0; row < 3u; ++row) {
        float magnitude = 0.0f;
        for (tdm::dim_t col = 0; col < 3u; ++col) {
            magnitude = std::fmax(magnitude, std::fabs(world(row, col)));
        }
        block = std::fmax(block, magnitude);
        for (tdm::dim_t col = 0; col < 3u; ++col) {
            if (!(std::fabs(recomposed(row, col) - world(row, col)) <= kReproductionTolerance * magnitude)) {
                return false;
            }
        }
    }
    for (tdm::dim_t col = 0; col < 3u; ++col) {
        const float magnitude = std::fmax(block, std::fabs(world(3, col)));
        if (!(std::fabs(recomposed(3, col) - world(3, col)) <= kReproductionTolerance * magnitude)) {
            return false;
        }
    }
    return true;
}

}  // namespace

struct JointTransforms::Impl {
    struct Entry {
        PersistentId parent;  // on no cycle once constructed: a walk up ends
        tdm::fmat4 local;
        bool active;  // listed at the session's LOD; false: read for composition only
        bool dirty;
        bool trusted;      // false: a stored record was unreadable (read as its identity default); a commit staging it refuses
        bool derived;      // the local rests on the ancestors' worlds (setWorld, and the KeepWorld re-anchors under it)
        bool recomposed;   // the local recomposed through an inverse (setWorld, any KeepWorld re-anchor): its records are
                           // held within kRecomposeResidue
        std::size_t walk;  // the constructor's walk that passed the entry, for its cycle cut alone
    };

    using EntryMap = pma::UnorderedMap<PersistentId, Entry>;
    using ChildMap = pma::UnorderedMap<PersistentId, pma::Vector<PersistentId>>;
    using WorldMap = pma::UnorderedMap<PersistentId, tdm::fmat4>;

    pma::PolyAllocator<char> alloc;
    impl::RotationConvention conventions;
    // Keys are fixed at construction, and `children`, a walk's chain and a
    // commit's staged set hold those keys alone: a lookup of one hits, and
    // its end() test is for the compiler, which cannot see that.
    EntryMap entries;
    ChildMap children;
    mutable WorldMap worlds;  // memo; cleared by any set

    explicit Impl(dna3::MemoryResource* memRes) :
        alloc{memRes},
        conventions{},
        entries{impl::makeHashed<EntryMap>(alloc)},
        children{impl::makeHashed<ChildMap>(alloc)},
        worlds{impl::makeHashed<WorldMap>(alloc)} {
    }

    EntryMap::iterator activeEntry(PersistentId joint) {
        const auto entry = entries.find(joint);
        return entry != entries.end() && entry->second.active ? entry : entries.end();
    }

    EntryMap::const_iterator activeEntry(PersistentId joint) const {
        const auto entry = entries.find(joint);
        return entry != entries.end() && entry->second.active ? entry : entries.end();
    }

    // Lazy, memoized parent-chain composition over every entry, active or
    // not. Unknown joints (and joints past an unresolvable parent) read as
    // identity-parented.
    tdm::fmat4 worldOf(PersistentId joint) const {
        auto chain = impl::makeVec<PersistentId>(alloc);
        auto world = tdm::fmat4::identity();
        PersistentId cursor = joint;
        while (true) {
            const auto memo = worlds.find(cursor);
            if (memo != worlds.end()) {
                world = memo->second;
                break;
            }
            const auto entry = entries.find(cursor);
            if (entry == entries.end()) {
                break;
            }
            chain.push_back(cursor);
            if (entry->second.parent == cursor) {
                break;
            }
            cursor = entry->second.parent;
        }
        for (std::size_t i = chain.size(); i > 0; --i) {
            const auto entry = entries.find(chain[i - 1]);
            if (entry == entries.end()) {
                continue;
            }
            world = entry->second.local * world;
            worlds.emplace(chain[i - 1], world);
        }
        return world;
    }

    // Any ancestor whose stored rotation is unreadable in this session: a
    // world computed through it rests on a rotation the record never held,
    // and no edit to that ancestor within the session makes the record
    // readable - the repair is the record itself.
    bool ancestorUntrusted(PersistentId joint) const {
        PersistentId cursor = joint;
        while (true) {
            const auto entry = entries.find(cursor);
            if (entry == entries.end() || entry->second.parent == cursor) {
                return false;
            }
            cursor = entry->second.parent;
            const auto parent = entries.find(cursor);
            if (parent != entries.end() && !parent->second.trusted) {
                return true;
            }
        }
    }

    // The world of the joint's parent: the identity above a root or an
    // unknown parent.
    tdm::fmat4 worldAbove(PersistentId joint, const Entry& entry) const {
        return (entry.parent == joint || entries.count(entry.parent) == 0u) ? tdm::fmat4::identity() : worldOf(entry.parent);
    }

    // The active subtree below `joint`, riding along on unchanged locals
    // under its new world `world`: each world reproduced, since the residue
    // accepted at a re-anchored child's extent is an absolute error that a
    // descendant's cancelling offsets carry to a far smaller one.
    bool descendantsReproduce(PersistentId joint, const tdm::fmat4& world) const {
        const auto below = children.find(joint);
        if (below == children.end()) {
            return true;
        }
        for (std::size_t i = 0; i < below->second.size(); ++i) {
            const auto child = entries.find(below->second[i]);
            if (child == entries.end() || !reproduces(child->second.local, world, worldOf(below->second[i]))) {
                return false;
            }
            if (!descendantsReproduce(below->second[i], child->second.local * world)) {
                return false;
            }
        }
        return true;
    }

    // The world of `joint` in a commit's target: every staged joint composes
    // the local in `locals` (its written records', or its staged one), every
    // other the local the target's own records compose (`targets`, the
    // identity for a joint the target lacks); memoized into `memo` as
    // worldOf's is.
    using WrittenMap = pma::UnorderedMap<PersistentId, tdm::fmat4>;
    tdm::fmat4 worldThrough(PersistentId joint, const WrittenMap& locals, const WrittenMap& targets, WorldMap& memo) const {
        auto chain = impl::makeVec<PersistentId>(alloc);
        auto world = tdm::fmat4::identity();
        PersistentId cursor = joint;
        while (true) {
            const auto known = memo.find(cursor);
            if (known != memo.end()) {
                world = known->second;
                break;
            }
            const auto entry = entries.find(cursor);
            if (entry == entries.end()) {
                break;
            }
            chain.push_back(cursor);
            if (entry->second.parent == cursor) {
                break;
            }
            cursor = entry->second.parent;
        }
        for (std::size_t i = chain.size(); i > 0; --i) {
            const auto local = locals.find(chain[i - 1]);
            const auto target = targets.find(chain[i - 1]);
            world = (local != locals.end()     ? local->second
                     : target != targets.end() ? target->second
                                               : tdm::fmat4::identity()) *
                    world;
            memo.emplace(chain[i - 1], world);
        }
        return world;
    }

    // The nearest of `joint` and its ancestors whose staged records may still
    // be re-encoded a level further: `index` indexes `staged` by joint, a
    // level past None or exhausted is passed over. Returns the staged index,
    // or SIZE_MAX.
    using LevelMap = pma::UnorderedMap<PersistentId, std::size_t>;
    std::size_t downgradable(PersistentId joint, const LevelMap& index, const pma::Vector<bool>& exhausted) const {
        PersistentId cursor = joint;
        while (true) {
            const auto found = index.find(cursor);
            if (found != index.end() && !exhausted[found->second]) {
                return found->second;
            }
            const auto entry = entries.find(cursor);
            if (entry == entries.end() || entry->second.parent == cursor) {
                return SIZE_MAX;
            }
            cursor = entry->second.parent;
        }
    }

    // Whether `joint` or an ancestor is in `computed`: the joints whose
    // staged local the session computed, under which every world is
    // promised.
    bool underComputed(PersistentId joint, const WrittenMap& computed) const {
        PersistentId cursor = joint;
        while (true) {
            if (computed.count(cursor) != 0u) {
                return true;
            }
            const auto entry = entries.find(cursor);
            if (entry == entries.end() || entry->second.parent == cursor) {
                return false;
            }
            cursor = entry->second.parent;
        }
    }

    bool setLocal(PersistentId joint, const tdm::fmat4& local, ChildPolicy policy, bool derived, bool recomposed) {
        const auto entry = activeEntry(joint);
        if (entry == entries.end()) {
            return false;
        }
        if (bitwiseEqual(entry->second.local, local)) {
            // A clean joint stays clean for commit; a staged one takes the
            // repeat's provenance - a setLocal re-authoring a world-derived
            // value makes it a direct edit.
            if (entry->second.dirty) {
                entry->second.derived = derived;
                entry->second.recomposed = recomposed;
            }
            return true;
        }
        const auto pinned = policy == ChildPolicy::KeepWorld ? children.find(joint) : children.end();
        const auto inverse = pinned != children.end() ? tdm::affine::inverse(local) : tdm::fmat4::identity();
        const auto previous = entry->second.local;
        if (pinned != children.end()) {
            // Checked before the first entry moves, in the world frame worldOf
            // composes: the frame under J's parent can carry an extent the
            // ancestors cancel, hiding a world moved by rounding there.
            const auto parentWorld = local * worldAbove(joint, entry->second);
            for (std::size_t i = 0; i < pinned->second.size(); ++i) {
                const auto child = entries.find(pinned->second[i]);
                if (child == entries.end()) {
                    continue;
                }
                const auto childLocal = child->second.local * previous * inverse;
                if (!reproduces(childLocal, parentWorld, worldOf(pinned->second[i]))) {
                    return false;  // the re-anchored local keeps no finite world
                }
                if (!descendantsReproduce(pinned->second[i], childLocal * parentWorld)) {
                    return false;  // a world below the child would move
                }
            }
        }
        const bool rested = entry->second.derived;
        entry->second.local = local;
        entry->second.dirty = true;
        entry->second.derived = derived;
        entry->second.recomposed = recomposed;
        if (pinned != children.end()) {
            // The active direct children re-anchor; their subtrees ride
            // along with unchanged locals, preserving every world below
            // them (an inactive child is never re-anchored, so its subtree
            // moves with J). The world above J cancels out of the
            // re-anchored local, which rests on what J's own edit rests on,
            // on what J_old rested on, and on whatever C_old already rested
            // on.
            for (std::size_t i = 0; i < pinned->second.size(); ++i) {
                const auto child = entries.find(pinned->second[i]);
                if (child == entries.end()) {
                    continue;
                }
                const auto childLocal = child->second.local * previous * inverse;
                if (!bitwiseEqual(child->second.local, childLocal)) {
                    child->second.local = childLocal;
                    child->second.dirty = true;
                    child->second.derived = derived || rested || child->second.derived;
                    child->second.recomposed = true;
                }
            }
        }
        worlds.clear();
        return true;
    }
};

JointTransforms::JointTransforms(const dna3::Fragment& fragment, std::uint32_t lod, dna3::MemoryResource* memRes) :
    pImpl{dna3::makeScoped(dna3::PolyAllocatorCreate<Impl>{memRes}, dna3::PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
    dna3::LODSets sets{fragment.descriptor()};
    if (impl::lodSetsUnfetched(fragment, &sets) || !sets.readable()) {
        return;
    }
    pImpl->conventions = impl::rotationConventionOf(fragment);
    const auto residentIds = impl::chunkIds(fragment, pma::PolyAllocator<char>{memRes});
    for (const auto chunk : residentIds) {
        const auto joints = fragment.joints(chunk);
        const auto ids = joints.ids();
        const bool active = impl::lodSetOf(sets, true, chunk).activeAt(lod);
        const auto parents = joints.parentIds();
        const auto length = ids.length();
        for (LengthType i = 0; i < length; ++i) {
            if (ids[i] == PersistentId{}) {
                continue;
            }
            const auto parent = i < parents.length() ? parents[i] : ids[i];
            const auto read = readLocal(joints, i, pImpl->conventions);
            const Impl::Entry entry{parent, read.local, active, false, read.trusted, false, false, 0u};
            pImpl->entries.emplace(ids[i], entry);
        }
    }
    // Each joint is linked under its parent by the one walk that passes it. A
    // walk that meets its own number again has closed a cycle, whose members
    // are the entry met and its ancestors back to it; the member cut, linked
    // before the cycle closed, is unlinked.
    std::size_t walk = 0;
    for (auto it = pImpl->entries.begin(); it != pImpl->entries.end(); ++it) {
        ++walk;
        auto entry = it;
        while (entry != pImpl->entries.end() && entry->second.parent != entry->first && entry->second.walk == 0u) {
            entry->second.walk = walk;
            const auto parent = pImpl->entries.find(entry->second.parent);
            if (parent != pImpl->entries.end() && entry->second.active) {
                auto slot = pImpl->children.find(entry->second.parent);
                if (slot == pImpl->children.end()) {
                    const auto fresh = impl::makeVec<PersistentId>(pImpl->alloc);
                    slot = pImpl->children.emplace(entry->second.parent, fresh).first;
                }
                slot->second.push_back(entry->first);
            }
            entry = parent;
        }
        if (entry == pImpl->entries.end() || entry->second.walk != walk) {
            continue;
        }
        auto lowest = entry;
        for (auto member = pImpl->entries.find(entry->second.parent); member != pImpl->entries.end() && member != entry;
             member = pImpl->entries.find(member->second.parent)) {
            const auto a = member->first;
            const auto b = lowest->first;
            if (a.hi != b.hi ? a.hi < b.hi : a.lo < b.lo) {
                lowest = member;
            }
        }
        const auto slot = pImpl->children.find(lowest->second.parent);
        if (lowest->second.active && slot != pImpl->children.end()) {
            for (std::size_t i = 0; i < slot->second.size(); ++i) {
                if (slot->second[i] == lowest->first) {
                    slot->second[i] = slot->second.back();
                    slot->second.pop_back();
                    break;
                }
            }
            if (slot->second.empty()) {
                pImpl->children.erase(slot);
            }
        }
        lowest->second.parent = lowest->first;
    }
}

JointTransforms::JointTransforms(JointTransforms&& other) noexcept = default;

JointTransforms& JointTransforms::operator=(JointTransforms&& other) noexcept = default;

JointTransforms::~JointTransforms() = default;

bool JointTransforms::contains(PersistentId joint) const {
    return pImpl->activeEntry(joint) != pImpl->entries.end();
}

tdm::fmat4 JointTransforms::localOf(PersistentId joint) const {
    const auto entry = pImpl->activeEntry(joint);
    return entry != pImpl->entries.end() ? entry->second.local : tdm::fmat4::identity();
}

tdm::fmat4 JointTransforms::worldOf(PersistentId joint) const {
    return pImpl->activeEntry(joint) != pImpl->entries.end() ? pImpl->worldOf(joint) : tdm::fmat4::identity();
}

bool JointTransforms::setLocal(PersistentId joint, const tdm::fmat4& local, ChildPolicy policy) {
    return pImpl->setLocal(joint, local, policy, false, false);
}

bool JointTransforms::setWorld(PersistentId joint, const tdm::fmat4& world, ChildPolicy policy) {
    const auto entry = pImpl->activeEntry(joint);
    if (entry == pImpl->entries.end()) {
        return false;
    }
    if (bitwiseEqual(world, pImpl->worldOf(joint))) {
        return true;
    }
    const auto parentWorld = pImpl->worldAbove(joint, entry->second);
    const auto local = world * tdm::affine::inverse(parentWorld);
    if (!reproduces(local, parentWorld, world)) {
        return false;  // an axis of the chain's inverse or a term of the product overflowed, or a translation float cannot place
    }
    return pImpl->setLocal(joint, local, policy, true, true);
}

Result JointTransforms::commit(dna3::Fragment* fragment) const {
    if (fragment == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (impl::descriptorHeldUnloaded(*fragment)) {
        return Result{Status::Incomplete, 0u};
    }
    if (!impl::isMutable(*fragment)) {
        return Result{Status::ImmutableBacking, 0u};
    }
    const auto conventions = impl::rotationConventionOf(*fragment);
    // Stage everything fallible before the first byte moves.
    struct Staged {
        PersistentId id;
        std::uint32_t chunk;
        LengthType slot;
        WireTRS values;  // canonical component order; written in the target's tag order
        dna3::JointAttribute3 translationTags;
        dna3::JointAttribute4 rotationTags;
        dna3::JointAttribute3 scaleTags;
        TargetRotation held;
        bool quaternion;
        bool recomposed;
    };
    auto staged = impl::makeVec<Staged>(pImpl->alloc);
    const auto residentIds = impl::chunkIds(*fragment, pImpl->alloc);
    // Read-only handle: a read-write joints() acquisition would insert missing
    // units (growing the LOD axis) BEFORE the snapshot exists.
    const dna3::Fragment& cfrag = *fragment;
    for (auto it = pImpl->entries.begin(); it != pImpl->entries.end(); ++it) {
        if (!it->second.dirty) {
            continue;
        }
        if (!it->second.trusted || (it->second.derived && pImpl->ancestorUntrusted(it->first))) {
            return Result{Status::InvalidSource, 0u};  // a record of its own, or a rotation its world rests on, was unreadable
        }
        Staged item{};
        item.id = it->first;
        if (!impl::findJointSlot(cfrag, residentIds, item.id, item.chunk, item.slot)) {
            return Result{Status::InvalidTarget, 0u};  // staged joint absent from the target
        }
        // Encoded in the TARGET's storage representation for the joint, in
        // its tag order.
        const auto targetJoints = cfrag.joints(item.chunk);
        item.translationTags = impl::tagsAt(targetJoints.neutralTranslationAttributes(), item.slot);
        item.rotationTags = impl::tagsAt(targetJoints.neutralRotationAttributes(), item.slot);
        item.scaleTags = impl::tagsAt(targetJoints.neutralScaleAttributes(), item.slot);
        const bool quaternion = impl::storesQuaternion(item.rotationTags);
        // The target's own records, decoded: kept when they already describe
        // the staged block or rotation; an absent or all-zero quaternion
        // record reads as the identity but is no record to keep - the
        // identity quaternion is.
        const auto targetRotations = targetJoints.neutralRotations();
        const auto targetScales = targetJoints.neutralScales();
        const tdm::fvec4 stored = item.slot < targetRotations.length()
                                      ? impl::decodeRotation(targetRotations[item.slot], item.rotationTags)
                                      : tdm::fvec4{};
        TargetRotation held{};
        held.record = quaternion && isZero(stored) ? identityQuaternion() : stored;
        held.scale = item.slot < targetScales.length()
                         ? impl::decodeRecord(targetScales[item.slot], item.scaleTags, dna3::JointAttribute::ScaleX)
                         : tdm::fvec3{1.0f, 1.0f, 1.0f};
        tdm::fmat4 heldMatrix;
        held.readable = rotationOf(held.record, quaternion, conventions, heldMatrix);
        held.matrix = heldMatrix.submat<3, 3>(0u, 0u);
        if (!decomposeLocal(it->second.local, conventions, quaternion, held, it->second.recomposed, Hold::Records, item.values)) {
            return Result{Status::InvalidTarget, 0u};  // no wire encoding (mirrored/sheared/collapsed, unless held as stored)
        }
        item.held = held;
        item.quaternion = quaternion;
        item.recomposed = it->second.recomposed;
        staged.push_back(item);
    }
    if (staged.empty()) {
        return Result{};
    }
    // The records are checked as one set, in the target's frame: every active
    // joint under a computed stage composes two worlds through the target's
    // own records for the joints the commit leaves alone - the one its
    // written records compose, through every staged joint's written records,
    // and the one the staged locals compose - and the first must reproduce
    // the second, so holds within the residue cannot add up along a chain.
    // A miss re-encodes, one level further, the holds of the nearest staged
    // joint at or above each missing one - the signed stored scale kept with
    // the rotation re-encoded, then nothing kept; a level the joint cannot
    // decompose at is passed over - until the set reproduces or no hold is
    // left to give: InvalidTarget.
    auto computed = impl::makeHashed<Impl::WrittenMap>(pImpl->alloc);
    const tdm::fmat4 unset = {};
    for (std::size_t i = 0; i < staged.size(); ++i) {
        if (staged[i].recomposed) {
            computed.emplace(staged[i].id, unset);
        }
    }
    if (!computed.empty()) {
        auto index = impl::makeHashed<Impl::LevelMap>(pImpl->alloc);
        auto stagedLocals = impl::makeHashed<Impl::WrittenMap>(pImpl->alloc);
        auto targets = impl::makeHashed<Impl::WrittenMap>(pImpl->alloc);
        for (std::size_t i = 0; i < staged.size(); ++i) {
            index.emplace(staged[i].id, i);
            const auto entry = pImpl->entries.find(staged[i].id);
            if (entry != pImpl->entries.end()) {
                stagedLocals.emplace(staged[i].id, entry->second.local);
            }
        }
        for (auto it = pImpl->entries.begin(); it != pImpl->entries.end(); ++it) {
            if (!it->second.active || !pImpl->underComputed(it->first, computed)) {
                continue;
            }
            PersistentId cursor = it->first;
            while (true) {
                if (index.count(cursor) == 0u && targets.count(cursor) == 0u) {
                    std::uint32_t chunk = 0;
                    LengthType slot = 0;
                    const tdm::fmat4 target = impl::findJointSlot(cfrag, residentIds, cursor, chunk, slot)
                                                  ? readLocal(cfrag.joints(chunk), slot, conventions).local
                                                  : tdm::fmat4::identity();
                    targets.emplace(cursor, target);
                }
                const auto entry = pImpl->entries.find(cursor);
                if (entry == pImpl->entries.end() || entry->second.parent == cursor) {
                    break;
                }
                cursor = entry->second.parent;
            }
        }
        auto levels = impl::makeVec<Hold>(pImpl->alloc);
        auto exhausted = impl::makeVec<bool>(pImpl->alloc);
        levels.assign(staged.size(), Hold::Records);
        exhausted.assign(staged.size(), false);
        auto written = impl::makeHashed<Impl::WrittenMap>(pImpl->alloc);
        auto downgrade = impl::makeVec<std::size_t>(pImpl->alloc);
        for (std::size_t round = 0; round <= 3u * staged.size(); ++round) {
            written.clear();
            for (std::size_t i = 0; i < staged.size(); ++i) {
                const tdm::fmat4 stored = storedLocal(staged[i].values, conventions, staged[i].quaternion);
                written.emplace(staged[i].id, stored);
            }
            auto writtenWorlds = impl::makeHashed<Impl::WorldMap>(pImpl->alloc);
            auto stagedWorlds = impl::makeHashed<Impl::WorldMap>(pImpl->alloc);
            downgrade.clear();
            for (auto it = pImpl->entries.begin(); it != pImpl->entries.end(); ++it) {
                if (!it->second.active || !pImpl->underComputed(it->first, computed)) {
                    continue;
                }
                const auto local = written.find(it->first);
                const auto target = targets.find(it->first);
                const bool rooted = it->second.parent == it->first || pImpl->entries.count(it->second.parent) == 0u;
                const auto parentWorld =
                    rooted ? tdm::fmat4::identity() : pImpl->worldThrough(it->second.parent, written, targets, writtenWorlds);
                if (reproduces(local != written.end()    ? local->second
                               : target != targets.end() ? target->second
                                                         : tdm::fmat4::identity(),
                               parentWorld,
                               pImpl->worldThrough(it->first, stagedLocals, targets, stagedWorlds))) {
                    continue;
                }
                const auto candidate = pImpl->downgradable(it->first, index, exhausted);
                if (candidate == SIZE_MAX) {
                    return Result{Status::InvalidTarget, 0u};  // no hold left to give above a world the records miss
                }
                bool listed = false;
                for (std::size_t i = 0; i < downgrade.size() && !listed; ++i) {
                    listed = downgrade[i] == candidate;
                }
                if (!listed) {
                    downgrade.push_back(candidate);
                }
            }
            if (downgrade.empty()) {
                break;
            }
            for (std::size_t i = 0; i < downgrade.size(); ++i) {
                const auto k = downgrade[i];
                const auto entry = pImpl->entries.find(staged[k].id);
                if (entry == pImpl->entries.end()) {
                    continue;
                }
                const auto& local = entry->second.local;
                auto next = levels[k] == Hold::Records ? Hold::Scale : Hold::None;
                WireTRS values{};
                bool encoded =
                    decomposeLocal(local, conventions, staged[k].quaternion, staged[k].held, staged[k].recomposed, next, values);
                if (!encoded && next == Hold::Scale) {
                    // The signed stored scale left the block no proper rotation (a
                    // mirror the staged block no longer carries): passed over.
                    next = Hold::None;
                    encoded = decomposeLocal(local,
                                             conventions,
                                             staged[k].quaternion,
                                             staged[k].held,
                                             staged[k].recomposed,
                                             next,
                                             values);
                }
                if (encoded) {
                    staged[k].values = values;
                    levels[k] = next;
                }
                exhausted[k] = next == Hold::None;  // nothing below it is left to give, decomposed or not
            }
            if (round == 3u * staged.size()) {
                return Result{Status::InvalidTarget, 0u};
            }
        }
    }
    // Snapshot so a mid-way column-resize refusal restores instead of
    // leaving a partial write; a failed restore leaves the target EMPTY,
    // which SwapFailed reports.
    auto snapshot = impl::captureSnapshot(*fragment, pImpl->alloc.getMemoryResource());
    if (!snapshot) {
        return Result{Status::CommitFailed, 0u};  // nothing touched yet
    }
    const auto restore = [&fragment, &snapshot]() { return impl::restoreSnapshot(fragment, snapshot); };
    for (std::size_t i = 0; i < staged.size(); ++i) {
        auto joints = fragment->joints(staged[i].chunk);
        const auto numSlots = joints.ids().length();
        // Author absent/short columns to full entry count (Propagation::Off:
        // sibling columns are not entry-locked to this one). Fresh entries
        // read as identity - zero for T and Euler R, the identity
        // quaternion for quaternion R, one for S.
        if (joints.neutralTranslations().length() < numSlots &&
            !joints.neutralTranslations().resize(numSlots, n2io::Propagation::Off)) {
            return Result{restore() ? Status::CommitFailed : Status::SwapFailed, 0u};
        }
        const auto rotationSlots = joints.neutralRotations().length();
        if (rotationSlots < numSlots) {
            if (!joints.neutralRotations().resize(numSlots, n2io::Propagation::Off)) {
                return Result{restore() ? Status::CommitFailed : Status::SwapFailed, 0u};
            }
            auto grown = joints.neutralRotations();
            const auto tags = static_cast<const dna3::Fragment&>(*fragment).joints(staged[i].chunk).neutralRotationAttributes();
            for (LengthType entry = rotationSlots; entry < numSlots; ++entry) {
                const auto entryTags = impl::tagsAt(tags, entry);
                if (impl::storesQuaternion(entryTags)) {
                    grown[entry] = impl::encodeRotation(identityQuaternion(), entryTags);
                }
            }
        }
        const auto scaleSlots = joints.neutralScales().length();
        if (scaleSlots < numSlots) {
            if (!joints.neutralScales().resize(numSlots, n2io::Propagation::Off)) {
                return Result{restore() ? Status::CommitFailed : Status::SwapFailed, 0u};
            }
            auto grown = joints.neutralScales();
            for (LengthType entry = scaleSlots; entry < numSlots; ++entry) {
                grown[entry] = tdm::fvec3{1.0f, 1.0f, 1.0f};
            }
        }
        joints.neutralTranslations()[staged[i].slot] =
            impl::encodeRecord(staged[i].values.t, staged[i].translationTags, dna3::JointAttribute::TranslationX);
        joints.neutralRotations()[staged[i].slot] = impl::encodeRotation(staged[i].values.r, staged[i].rotationTags);
        joints.neutralScales()[staged[i].slot] =
            impl::encodeRecord(staged[i].values.s, staged[i].scaleTags, dna3::JointAttribute::ScaleX);
    }
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto written = static_cast<n2io::SizeType>(staged.size());
    N2IO_IGNORE_USELESS_CAST_POP
    return Result{Status::Ok, written};
}

}  // namespace dna3algo
