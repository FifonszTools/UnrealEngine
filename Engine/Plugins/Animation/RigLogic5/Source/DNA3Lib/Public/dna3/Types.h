// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3/Defs.h"

#include <n2io/TypeDefs.h>

#include <tdm/Vec.h>

#include <cstddef>
#include <cstdint>

// Cross-cutting public types, kept out of DNA.h so view headers can name
// them without cycling through Fragment.h.

namespace dna3 {

// The declared LOD axis may not span more positions than this - the
// UnitLayout gate, Descriptor::setNumLODs and the composition resolver's walk over the
// character's axis refuse a count past it: a code-side POLICY the code may
// change at any time without touching the format (the stored field keeps
// its width). Every walk over the declared axis is linear in the count and
// allocates in proportion to it; no rig has declared more than 8, so a
// count past this is a crafted-file signature.
constexpr std::uint32_t kMaxNumLODs = 256u;

// The LODs first..last, both ends inclusive; LOD 0 is the highest detail.
// None where first > last.
struct LODRange {
    std::uint32_t first;
    std::uint32_t last;

    // The number of LODs in the range: 0 where first > last (kNoLOD
    // included), never wrapping; in 64 bits, so {0, UINT32_MAX} is exact.
    constexpr n2io::LengthType length() const {
        return (first > last) ? n2io::LengthType{0u} : static_cast<n2io::LengthType>(last) - first + 1u;
    }
};

// Returned in `Result` by value (no thread-local errno) so async callbacks
// compose.
enum class Status : std::uint16_t {
    Ok = 0,
    InvalidHeader,
    CorruptManifest,
    LoadFailed,
    Collision,
    NullArgument,
    UnitNotFound,
    ConversionFailed,
    SaveFailed,
    UnitNotResident,
    // Single-partition entry point handed a blob with zero or several
    // partitions; `data` = the partition count.
    NotSinglePartition,
    // Static SavePolicy refusal (Verbatim with a filter, or on a Reloadable
    // backing) - a caller bug, distinct from the I/O-tier SaveFailed so
    // retry loops don't spin on it.
    InvalidSavePolicy,
    // A blob's, a fragment's or a set of givers' `databaseId` disagrees
    // with the aggregator's. Rejected before any mutation.
    IncompatibleDatabase,
    // Mutating entry point on a non-Mutable backing - except remap and
    // convert, whose own refusal codes (RemapFailed, ConversionFailed) cover
    // it. Fragment untouched.
    ImmutableBacking,
    // Backing isn't Mutable, a DNA holds the fragment and the databaseId
    // would change, the new asset/fragment id exceeds the 24-bit wire
    // identity fields, or the retag would collapse two identity tuples.
    // Fragment untouched.
    RemapFailed,
    // A Unit this build cannot type for the operation at hand. A mutable
    // load refuses a unit whose type the schema declares at another version
    // (its metadata unit included) and lets a unit of a type no schema
    // declares round-trip; remap and the byte-order conversion refuse any
    // unit they cannot type - every id must be retagged, every word swapped
    // (`data` = such entries on remap); `insert(units)` refuses a key at
    // another file version than the fragment's.
    UnknownUnit,
    // A Unit's interior failed the unit-layout gate: offsets escaping its
    // byte range or off their declared-order position, a parallel column at
    // another length than its key - and,
    // under `validate(UnitLayout)` alone, an ordinal counter past its
    // ceiling or a declared LOD span past kMaxNumLODs. `validate(UnitLayout)`,
    // the byte-order conversion, a mutable load whose counter array or key
    // column it cannot read within its unit (a span escaping the unit or
    // aliasing its fixed words), `insert(filter)` over LOD columns not
    // within the descriptor's bytes and the table read at a diverged table report
    // it; the manifest gates report CorruptManifest.
    CorruptUnit,
    // The walk stopped short: a ReferenceEditor's Cancel or a table edit
    // walk that stopped, the edits made before it standing - a normal
    // outcome, not a defect, yet non-Ok
    // (`operator bool` is Ok-only); test `status == Cancelled` to tell it
    // from a failure.
    Cancelled,
    // The OrdinalCounters tier (a mutable load runs it) found a kept id
    // table - the base schema's or an attached extension's - storing an
    // own-tagged id whose ordinal is at or past (or has no) persisted
    // next-ordinal cell for the id's own kind: the next grow of that kind
    // would repeat a stored id. The rule is dna3algo's OrdinalCounterBehind
    // finding.
    OrdinalCounterBehind,
    // The store cannot grow to what the operation needs. Fragment
    // untouched.
    Unaddressable,
    // The Padding tier found a byte no field occupies that is not zero - in
    // the padding of a described type, in the alignment tail behind a
    // unit's root or behind one of its slots, or between the IndexTable and
    // the Index entries -, bytes behind a unit's last slot, a slot not
    // starting where the one before it ends or reaching outside its unit, or
    // Index entries starting off the aligned manifest head. A by-value
    // write leaves the caller's bytes in padding, and a
    // Pointer cleared where no dispatcher claimed its unit leaves the target
    // behind the last slot, until a Canonical save or compact under a schema
    // declaring the unit; a Mutable load carries the stream's manifest head as
    // it is until either; so a live image or a Verbatim save may answer it
    // with nothing wrong in its content. The tiers checked after Padding
    // (OrdinalCounters, Hash, an extension's gates) are not checked.
    PaddingNotZero,
    // A load installed an image whose file version is above
    // `FileVersion::latest`; `data` = that file version. A normal outcome,
    // not a defect, yet non-Ok, as Cancelled is: `Result::supported` tells
    // it from a refusal.
    NewerFileVersion,
    // Two file versions where an image holds one: `DNA::save` over
    // fragments at different file versions, `validate(IndexTable)` over a
    // unit of a declared type stored at another unit version than the
    // header's file version selects.
    MixedFileVersions,
    // A load installed an image whose file version is below
    // `FileVersion::latest`; `data` = that file version. A notice, as
    // NewerFileVersion is. No load answers it while `FileVersion::latest` is
    // `FileVersion::minSupported`.
    OlderFileVersion,
    // A unit stands at a declaration its schema states `n2io::NeedsConvert`.
    // Answered by no code in this version.
    ConvertRequired,

    Count,  // sentinel - keep last
};

DNA3API const char* statusName(Status status);

// `data` is op-specific: save = bytes written, load = the extent of the
// backing installed (the stored file version under NewerFileVersion and
// OlderFileVersion), evict = Units evicted; 0 where unused.
struct Result {
    Status status;
    n2io::SizeType data;

    Result() :
        status(Status::Ok),
        data(0) {
    }
    Result(Status s, n2io::SizeType d) :
        status(s),
        data(d) {
    }

    explicit operator bool() const {
        return status == Status::Ok;
    }

    // Whether a load left the image it read open and standing as stored: Ok,
    // or a notice on that image (NewerFileVersion, OlderFileVersion). Every
    // other answer of a load is a refusal that opened nothing.
    bool supported() const {
        return status == Status::Ok || status == Status::NewerFileVersion || status == Status::OlderFileVersion;
    }
};

// What a compact captures beside its Result.
struct CompactInfo {
    // Resident units neither the DNA schema nor an attached extension
    // declares - those of an extension whose wrapper is detached, or of a
    // schema this build does not know. Compact checks no byte of one and
    // carries it as it is.
    n2io::LengthType undeclaredUnits;

    CompactInfo() :
        undeclaredUnits(0) {
    }
};

// Canonical cleans in place first (compact + hash refresh + runtime-flag
// strip) so two successive saves are byte-identical and validate(Hash)
// passes on reload. Verbatim emits the live bytes untouched: a
// side-effect-free snapshot that loads normally and carries its runtime
// Dirty flags until cleaned.
enum class SavePolicy : std::uint8_t {
    Canonical,
    Verbatim,
};

// Tie-break for (UnitType, lod) lookups when several loaded fragments
// contribute.
enum class ResolvePolicy : std::uint8_t {
    // Baseline-sticky: base rig, later patches fill gaps.
    FindFirst,
    // Layered-override: mod / skin pattern.
    FindLast,
};

// Validation gates. `load()` runs Header + IndexTable unconditionally
// (cheap structural memory-safety gates) and a mutable load adds
// OrdinalCounters over the installed bytes; UnitLayout, Padding and Hash
// walk payloads and, like an explicit OrdinalCounters, are opt-in via
// validate(tiers, units). On a streaming backing the payload gates
// (UnitLayout, Padding, Hash, OrdinalCounters) answer UnitNotResident while
// a Unit they check is not Ready. A validate runs the tiers selected and no
// other. UnitLayout, Padding and OrdinalCounters read through Header +
// IndexTable and presume they have passed on these bytes: over bytes where
// they have not, a payload tier may read out of bounds. A load's own gate
// covers them, for bytes not changed since; a caller selects
// `Header | IndexTable` beside a payload tier over bytes that may have
// changed since their load.
//   - Header     : ImageHeader fields; format identity.
//   - IndexTable : per-Index envelope bounds + inter-Index disjointness;
//                  rejects OOB and overlap amplification. Under `validate`
//                  alone, the file version rule (MixedFileVersions) and
//                  the Derived rule (CorruptManifest).
//   - UnitLayout : every walk-reachable Array/Pointer targets inside
//                  [unitStart, unitEnd); intra-Unit regions disjoint.
//   - Hash       : manifestHash + per-Index hash. Integrity only, not
//                  forgery-resistant. No prerequisites.
//   - OrdinalCounters : every own-tagged ordinal a kept id table's key
//                  column stores lies below the partition's persisted
//                  next-ordinal cell for its kind (OrdinalCounterBehind), the
//                  cells and key columns readable within their units
//                  (CorruptUnit), every unit of a declared type at a declared
//                  version, the metadata unit included (UnknownUnit); linear
//                  in the kept id tables' ids.
//   - Padding    : every byte of a unit or of the manifest head no field
//                  occupies is zero, the Index entries start at the
//                  aligned manifest head and a unit ends where its last
//                  slot ends, the stored form a
//                  Canonical save leaves (PaddingNotZero); each slot it
//                  walks is checked to start where the one before it ends
//                  and to end inside its unit before a byte of it is read.
//   - Structural : the three tiers past which typed reads are safe; a
//                  mask, not a tier of its own.
enum class ValidationTier : std::uint32_t {
    None = 0u,
    Header = 1u << 0,
    IndexTable = 1u << 1,
    UnitLayout = 1u << 2,
    Hash = 1u << 3,
    OrdinalCounters = 1u << 4,
    Padding = 1u << 5,
    Structural = Header | IndexTable | UnitLayout,
    All = Header | IndexTable | UnitLayout | Hash | OrdinalCounters | Padding,
};

constexpr ValidationTier operator|(ValidationTier a, ValidationTier b) {
    return static_cast<ValidationTier>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}
constexpr ValidationTier operator&(ValidationTier a, ValidationTier b) {
    return static_cast<ValidationTier>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}
constexpr bool any(ValidationTier a, ValidationTier b) {
    return (a & b) != ValidationTier::None;
}

// Every stored dna3 enum is `std::uint8_t` with value 0x00 the invalid /
// unbound state.

// One channel of a joint's animatable state; a delta group's blocks form a
// sparse matrix keyed by (jointId, attribute), one column per driving
// control. Closed library enum, unlike the open `n2io::ObjectType`. Four
// contiguous families: translation, Euler rotation (angles in the rig's
// rotation measure and order), quaternion rotation, scale.
enum class JointAttribute : std::uint8_t {
    Invalid = 0x00,
    TranslationX = 0x01,
    TranslationY = 0x02,
    TranslationZ = 0x03,
    EulerX = 0x04,
    EulerY = 0x05,
    EulerZ = 0x06,
    QuaternionX = 0x07,  // a joint's quaternion delta column (QuaternionX..W
                         // rows) is the unit quaternion of the control's
                         // rotation: the pose is the neutral composed
                         // multiplicatively with the controls' weighted
                         // rotations, and the all-zero record reads as the
                         // identity, so a sparse or elided column is the
                         // identity
    QuaternionY = 0x08,
    QuaternionZ = 0x09,
    QuaternionW = 0x0A,
    ScaleX = 0x0B,
    ScaleY = 0x0C,
    ScaleZ = 0x0D,
};

// ScaleZ is the last tag: append after it and move this.
constexpr std::size_t kNumJointAttributes = static_cast<std::size_t>(JointAttribute::ScaleZ) + 1u;

// The X / Y / Z (/ W) tags of a family are consecutive: the sparse-row
// machinery addresses a family as `familyX + component`.
static_assert(
    static_cast<std::uint8_t>(JointAttribute::TranslationY) == static_cast<std::uint8_t>(JointAttribute::TranslationX) + 1u &&
        static_cast<std::uint8_t>(JointAttribute::TranslationZ) == static_cast<std::uint8_t>(JointAttribute::TranslationX) + 2u &&
        static_cast<std::uint8_t>(JointAttribute::EulerY) == static_cast<std::uint8_t>(JointAttribute::EulerX) + 1u &&
        static_cast<std::uint8_t>(JointAttribute::EulerZ) == static_cast<std::uint8_t>(JointAttribute::EulerX) + 2u &&
        static_cast<std::uint8_t>(JointAttribute::QuaternionY) == static_cast<std::uint8_t>(JointAttribute::QuaternionX) + 1u &&
        static_cast<std::uint8_t>(JointAttribute::QuaternionZ) == static_cast<std::uint8_t>(JointAttribute::QuaternionX) + 2u &&
        static_cast<std::uint8_t>(JointAttribute::QuaternionW) == static_cast<std::uint8_t>(JointAttribute::QuaternionX) + 3u &&
        static_cast<std::uint8_t>(JointAttribute::ScaleY) == static_cast<std::uint8_t>(JointAttribute::ScaleX) + 1u &&
        static_cast<std::uint8_t>(JointAttribute::ScaleZ) == static_cast<std::uint8_t>(JointAttribute::ScaleX) + 2u,
    "JointAttribute families must stay consecutive");

// The attribute of each stored component of a vector record, slot by slot:
// a translation or scale neutral names TranslationX..Z / ScaleX..Z, a
// rotation record (a joint's neutral, a SplitJoint's rotation) its Euler or
// quaternion components. An Invalid tag reads as the slot's canonical-order
// default - TranslationX..Z, ScaleX..Z, EulerX..Z with the fourth rotation
// slot unused - so an unauthored column is the canonical order and a
// quaternion record names all four of its components. Readers resolve
// every value by its tag. tdm's vector over the enum: the record's layout
// and indexing, no arithmetic.
using JointAttribute3 = tdm::vec<3, JointAttribute>;
using JointAttribute4 = tdm::vec<4, JointAttribute>;

// Control flavour lives in `PersistentId::objectType()`, not a parallel
// column: each flavour (Raw / PSD / ML / RBF / Extension / GUI) has its own
// ObjectType, id table and SlotMap, so a mixed `Array<PersistentId>` routes
// each PID to its owner and deleting one flavour leaves the rest intact.

// Whether an expression's phases carry their own data. Stored per
// expression; the PSD role (complex, target, corrective) is read from
// PSDDefinition membership, never stored a second time.
enum class ExpressionType : std::uint8_t {
    Invalid = 0x00,
    Authored = 0x01,  // The phases own their data: a sculpted base, a target.
    Computed = 0x02,  // A phase's value is its function: a split, a sum, a corrective.
};

// How a phase computes its value from other phases. The phase carries
// this tag plus the operand lists the kind needs; unused lists stay
// empty.
enum class ExpressionFunctionType : std::uint8_t {
    Invalid = 0x00,
    // sum(multipliers[i] * inputPhaseIds[i]), multipliers signed (a
    // difference is a negative multiplier). On an Authored phase it states
    // what the phase's own data follows (a dynamic target); on a Computed
    // phase it is the value. With no inputs on an Authored phase: a plain
    // base or target.
    Combine = 0x01,
    // Mask one source phase into N children. Always Computed.
    Split = 0x02,
};

// Welding indirection into the mesh's position / UV / normal pools (OBJ's
// `v/vt/vn` per-face-vertex layout). `uvIndex` is shared across the mesh's
// UV sets: same welding topology, only the coord values differ.
struct VertexLayout {
    std::uint32_t positionIndex;
    std::uint32_t uvIndex;
    std::uint32_t normalIndex;
};

enum class DeformationType : std::uint8_t {
    Invalid = 0x00,
    JointsOnly = 0x01,
    BlendShapesOnly = 0x02,
    JointsAndBlendShapes = 0x03,
};

// Per-vertex symmetry classification; NoSymmetry = no pairing.
enum class SymmetrySide : std::uint8_t {
    Invalid = 0x00,
    NoSymmetry = 0x01,
    Left = 0x02,
    Right = 0x03,
    Center = 0x04,
};

enum class ShaderType : std::uint8_t {
    Invalid = 0x00,
    Blinn = 0x01,
    DX11 = 0x02,
};

// Local axis a twist/swing group reads as the twist axis of the input
// quaternion.
enum class TwistAxis : std::uint8_t {
    Invalid = 0x00,
    X = 0x01,
    Y = 0x02,
    Z = 0x03,
};

struct TwistWeight {
    float positive;
    float negative;
};

// The form a twist's or swing's blend weights are read in: it names the base
// of the power base^(1 - w) an output receives.
enum class BlendType : std::uint8_t {
    Invalid = 0x00,
    CounterRotation = 0x01,
    Direct = 0x02,
};

// A constraint's offset transform: a translation, a unit quaternion
// rotation and a per-element scale factor. The all-zero value of a field
// is its STORED identity (no translation, the identity rotation, unit
// scale), so an unauthored record is the identity offset and the
// canonical form of an identity field is zero; a literal unit scale reads
// the same, and validation checks neither.
struct TransformOffset {
    tdm::fvec3 translation;
    tdm::fvec4 rotation;
    tdm::fvec3 scale;
};

// Which of a constraint entry's offset columns the consumer derives; the
// other, where the table has one, is read as stored:
//
//   Stored                 neither: `targetOffsets` and `offsets` both as stored
//   BindPoseTargetOffsets  `targetOffsets`, its stored cells unread
//   BindPoseOffset         `offsets`, its stored cell unread
//
// The derived column is the one under which the entry, the other column as
// stored, reproduces the constrained joint's neutral transform N when every
// joint it reads is at its neutral. With T_neutral(target_i) target i's
// transform and P the entry's result before `offsets`, both at that pose in
// the frame of the constrained joint's parent:
//
//   w_i                    = the `targetWeights` cell of target i, every control read as 1: no derived cell follows a control
//   BindPoseTargetOffsets  P.translation = N.translation - offsets.translation
//                          P.rotation    = N.rotation * inverse(offsets.rotation)
//                          P.scale       = N.scale / offsets.scale             per element
//                          Offset_i      = inverse(T_neutral(target_i)) * P    the `targetOffsets` cell of target i
//   BindPoseOffset         offsets.translation = N.translation - P.translation
//                          offsets.rotation    = inverse(P.rotation) * N.rotation
//                          offsets.scale       = N.scale / P.scale             per element
enum class OffsetSource : std::uint8_t {
    Invalid = 0x00,
    Stored = 0x01,
    BindPoseTargetOffsets = 0x02,
    BindPoseOffset = 0x03,
};

// BindPoseOffset is the last enumerator: append after it and move this.
constexpr std::size_t kNumOffsetSources = static_cast<std::size_t>(OffsetSource::BindPoseOffset) + 1u;

// How a transform constraint blends its targets' rotations: Shortest is
// the hemisphere-corrected blend, Average the quaternion average, Longest
// the blend the long way round; the rule that combines the targets is the
// evaluator's.
enum class InterpolationMode : std::uint8_t {
    Invalid = 0x00,
    Shortest = 0x01,
    Average = 0x02,
    Longest = 0x03,
};

// Longest is the last enumerator: append after it and move this.
constexpr std::size_t kNumInterpolationModes = static_cast<std::size_t>(InterpolationMode::Longest) + 1u;

// Where a direction constraint's up direction comes from: Object - towards the
// up object; ObjectRotation - the world-up vector carried in the up
// object's frame; NoUp - none, the roll about the aim axis is the
// evaluator's.
enum class WorldUpMode : std::uint8_t {
    Invalid = 0x00,
    Object = 0x01,
    ObjectRotation = 0x02,
    NoUp = 0x03,
};

// NoUp is the last enumerator: append after it and move this.
constexpr std::size_t kNumWorldUpModes = static_cast<std::size_t>(WorldUpMode::NoUp) + 1u;

// Blends pose contributions additively or interpolates between them.
enum class RBFSolverType : std::uint8_t {
    Invalid = 0x00,
    Additive = 0x01,
    Interpolative = 0x02,
};

// Distance between input joint state and each pose's target. The rotation
// metrics avoid the small-angle gimbal pathologies of raw Euclidean.
enum class RBFDistanceMethod : std::uint8_t {
    Invalid = 0x00,
    Euclidean = 0x01,
    Quaternion = 0x02,
    SwingAngle = 0x03,
    TwistAngle = 0x04,
};

enum class RBFFunctionType : std::uint8_t {
    Invalid = 0x00,
    Gaussian = 0x01,
    Exponential = 0x02,
    Linear = 0x03,
    Cubic = 0x04,
    Quintic = 0x05,
};

enum class RBFNormalizeMethod : std::uint8_t {
    Invalid = 0x00,
    OnlyNormalizeAboveOne = 0x01,
    AlwaysNormalize = 0x02,
};

// Whether the RBF solver auto-computes its kernel radius.
enum class AutomaticRadiusMode : std::uint8_t {
    Invalid = 0x00,
    On = 0x01,
    Off = 0x02,
};

enum class MLActivationFunctionType : std::uint8_t {
    Invalid = 0x00,
    Linear = 0x01,
    ReLU = 0x02,
    LeakyReLU = 0x03,
    Tanh = 0x04,
    Sigmoid = 0x05,
};

// Names the configuration unit whose entry, keyed by `mlOperationId`,
// configures an `MLOperation`.
enum class MLOperationType : std::uint8_t {
    Invalid = 0x00,
    Network = 0x01,           // forward pass over layers
    Gather = 0x02,            // controls -> work buffer
    WeightedSum = 0x03,       // weighted dependency sum
    ControlScatter = 0x04,    // work buffer -> controls
    TransformScatter = 0x05,  // work buffer -> joint attributes
};

// How a composition pair's follower joints correspond to its provider's:
// Positional - rank for rank over the two parts' Joint listings, which
// must be one length; Role - role for role over the roles the parts give
// their joints. Two Plain roles are one role when their words are equal,
// two others when their types are. Both parts give a Plain role, every
// Plain role of either side is matched on the other and none is repeated
// within a side; a role of another type pairs where both sides give it.
// Declared on the pair, never inferred from the roles a part gives.
enum class CorrespondenceMode : std::uint8_t {
    Invalid = 0x00,
    Positional = 0x01,
    Role = 0x02,
};

// Whether a character may go without a part of a part type.
enum class PartTypeRequirement : std::uint8_t {
    Invalid = 0x00,
    Optional = 0x01,
    Required = 0x02,
};

// What a role means to the code: a Plain role is a word alone; ChainStart
// and ChainEnd are the first and the last member of a part's chain, at
// most one of each per (part, member object type) pair.
enum class PartRoleType : std::uint8_t {
    Invalid = 0x00,
    Plain = 0x01,
    ChainStart = 0x02,
    ChainEnd = 0x03,
};

}  // namespace dna3
