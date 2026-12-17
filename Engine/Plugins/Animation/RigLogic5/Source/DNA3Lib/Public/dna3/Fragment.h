// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3/Access.h"
#include "dna3/Defs.h"
#include "dna3/Filters.h"
#include "dna3/Types.h"
#include "dna3/types/Aliases.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/Streaming.h>
#include <n2io/Unit.h>
#include <n2io/Utils.h>

#include <pma/ScopedPtr.h>

#include <cstdint>

namespace dna3 {

// Views are forward-declared: a by-value return type needs completeness at
// the call site only. Include the view header you call through, or
// <dna3/Views.h> for all of them.
struct AnimatedMapMapping;
template<class TAccess>
class AnimatedMapMappings;
template<class TAccess>
class AnimatedMaps;
template<class TAccess>
class BlendShapeChannels;
template<class TAccess>
class BlendShapeTargets;
template<class TAccess>
class DeltaBlocks;
template<class TAccess>
class DeltaGroups;
template<class TAccess>
class Descriptor;
struct ExpressionPhaseMeshDeformation;
template<class TAccess>
class ExpressionPhaseMeshDeformations;
template<class TAccess>
class ExpressionPhases;
template<class TAccess>
class Expressions;
template<class TAccess>
class ExtensionControls;
template<class TAccess>
class GUIControls;
struct GUIToRawMapping;
template<class TAccess>
class GUIToRawMappings;
template<class TAccess>
class GUIs;
template<class TAccess>
class JointSymmetries;
template<class TAccess>
class JointVisualMetadata;
template<class TAccess>
class Joints;
template<class TAccess>
class MLControls;
template<class TAccess>
class MLGathers;
template<class TAccess>
class MLGraphs;
template<class TAccess>
class MLNetworks;
template<class TAccess>
class MLOperations;
template<class TAccess>
class MLControlScatters;
template<class TAccess>
class MLTransformScatters;
template<class TAccess>
class MLWeightedSums;
struct MeshBlendShapeChannelMapping;
template<class TAccess>
class MeshBlendShapeChannelMappings;
template<class TAccess>
class MeshGeometries;
template<class TAccess>
class MeshRegions;
struct MeshShaderAssignment;
template<class TAccess>
class MeshShaderAssignments;
template<class TAccess>
class MeshSkins;
template<class TAccess>
class MeshSymmetries;
template<class TAccess>
class Meshes;
template<class TAccess>
class MixRegionSets;
template<class TAccess>
class MixRegions;
template<class TAccess>
class PSDControls;
template<class TAccess>
class PSDDefinitions;
template<class TAccess>
class Compositions;
template<class TAccess>
class PartMemberRoles;
template<class TAccess>
class PartMembers;
template<class TAccess>
class Parts;
template<class TAccess>
class ExternalObjects;
template<class TAccess>
class Vocabularies;
template<class TAccess>
class PartTypes;
template<class TAccess>
class PartRoles;
template<class TAccess>
class RBFControls;
template<class TAccess>
class RBFPoses;
template<class TAccess>
class RBFSolvers;
template<class TAccess>
class RawControls;
template<class TAccess>
class Shaders;
template<class TAccess>
class SkinTransfers;
template<class TAccess>
class SplitJoints;
template<class TAccess>
class SplitMapMasks;
template<class TAccess>
class SplitMaps;
template<class TAccess>
class Swings;
template<class TAccess>
class TransformConstraints;
template<class TAccess>
class DirectionConstraints;
template<class TAccess>
class TextureMapTypes;
template<class TAccess>
class TextureMaps;
template<class TAccess>
class TextureMasks;
template<class TAccess>
class Twists;
template<class TAccess>
class UVSets;

// The file versions the schema declares. A fragment is authored at
// `latest`. `minSupported` is the lowest file version this build converts
// from: a file below it is refused at load; a file from it to `latest` loads
// and `convert` moves it to any file version in that range; a file above
// `latest` loads as stored and no convert moves it. Adding one: append
// `vXY = n2io::rev(X, Y)`, declare the unit shapes, move `latest`; raising
// `minSupported` drops the declarations and converters below it in the same
// change. Cross-generation files (different high16) are rejected at load.
enum class FileVersion : n2io::VersionType {
    v30 = n2io::rev(3, 0),
    minSupported = v30,
    latest = v30,
};

class Fragment;

namespace ext {

struct Backing;

}  // namespace ext

// Variable-size element of DeltaBlockUnit's entries array; reached
// through `n2io::Buffer<n2io::Proxy<DeltaBlock>>`.
struct DeltaBlock;

class Fragment {
private:
    explicit Fragment(MemoryResource* memRes);

public:
    // New empty read-write fragment at `FileVersion::latest`; a file at
    // another file version is `convert` of it. (databaseId, assetId,
    // fragmentId) is the stable identity embedded in every PersistentId
    // assigned via `Buffer<PersistentId>::resize`.
    DNA3API static Fragment* create(n2io::DatabaseId databaseId,
                                    n2io::AssetId assetId,
                                    n2io::FragmentId fragmentId,
                                    MemoryResource* memRes = nullptr);

    // Empty shell for the content `load` overloads. Identity starts
    // (0, 0, 0) and is discovered from the loaded blob; a shell that
    // authors without loading assigns ids under (0, 0, 0).
    //
    // No backing is allocated until needed: a content load installs the
    // loaded image, an authoring/reading touch authors the empty backing.
    // That first touch is a mutation - do not race it across threads.
    DNA3API static Fragment* create(MemoryResource* memRes = nullptr);

    // A copy of `source`: the Verbatim save of its own partition loaded
    // into a fresh Mutable backing of the same identity, under a dispatcher
    // of every extension attached to `source` - a copy of a fragment is a
    // fragment under the same attached extensions, so the schema walk, the
    // edit hooks and the whole-image verbs answer over the copy as
    // `source`'s extensions answer over `source`; `source`'s wrappers stay
    // `source`'s.
    // A plain load attaches nothing. Null when `source` refuses the
    // Verbatim save (a Reloadable backing), its bytes refuse the stream
    // load's gates, or an attached extension yields no dispatcher over the
    // copy.
    DNA3API static Fragment* create(const Fragment& source, MemoryResource* memRes = nullptr);

    // A null instance is a no-op. A fragment over a streaming backing MUST
    // NOT be destroyed while enumerate() shows a `Unit::status()` Pending
    // (CancelToken alone is insufficient): while a Unit reads Pending the
    // source writes the block of its read and the completion writes the
    // backing. With none Pending its owning thread may destroy it, inside a
    // fetch()'s `cb` fired on that thread as well.
    DNA3API static void destroy(const Fragment* instance);

    // Read from the image header: `latest` as created, the loaded blob's
    // version as loaded - a value past the enumerators after a
    // NewerFileVersion load; `convert` moves it.
    DNA3API FileVersion fileVersion() const;

    // Convert in place to the layout `target` declares: per Index entry
    // whose UnitVersion differs, run the author's
    // `n2io::UnitConverter<TSrc, TDst>` into a new entry, evict the source,
    // then update the header version - the base schema's entries, then
    // each attached extension's own.
    //
    // Mutable backings only; non-Ok on Reloadable/ReadOnly backings, a
    // source or a target file version outside `FileVersion::minSupported` ..
    // `FileVersion::latest` (this build holds no declaration to convert
    // by), a missing UnitConverter, converter failure or an extension's
    // refusal. `target` is checked first and its refusal touches nothing: a
    // never-backed shell stays one.
    // Atomic across the base and every attached extension: on failure the
    // image is restored from one snapshot (one image-sized memcpy per
    // call, +1 on failure).
    //
    // The whole-image operations that type units - validate, convert,
    // compact, save, clean, remap, the stream load - drive the attached
    // extensions; the operations that do not type units
    // - fetch, evict, release, enumerate, unit, residentSize, dirty,
    // bytes, the zero-copy and streaming loads - take the IndexTable and
    // payload bytes as they are, so an extension has nothing to add to
    // them.
    DNA3API Result convert(FileVersion target);

    // `filter` is taken as given: a Required Unit it does not name is not
    // read. Every verb of this class taking a filter, the loads apart, asks
    // it with the fragment's LOD statement; one answering over a statement not held -
    // the descriptor not Ready, or its record past its bytes - makes the
    // verb refuse, nothing done: Refused here, false from enumerate,
    // UnitNotResident from the others. The schema walk of introspect asks
    // about declarations, not units, and does not refuse.
    DNA3API n2io::FetchStatus fetch(const n2io::ImageFilter* filter,
                                    n2io::ReadCallback cb,
                                    void* userData,
                                    n2io::CancelToken token = {});

    // Drop payload bytes of every Ready Unit passing `filter` (null =
    // the whole partition) but the Required ones; header and IndexTable
    // never evict.
    // `filter` is asked with a Unit's flags under the declaration of its
    // (type, version), an attached extension's included, else its entry's:
    // n2io::UnitFlagsFilter{n2io::flags::Derived, n2io::flags::None} passes
    // the Derived Units, the eviction the clean, remap, the reference edits
    // and dna3algo::Remove run. On a resident Mutable backing an evict
    // taking a Unit that is not Derived takes every Derived Unit of the
    // partition with it; one of Derived Units alone takes no other.
    // `Result::data` = Units evicted, those included.
    //
    // Reloadable: the Unit's block returns to the allocator at once - a
    // Buffer or view over it is retired, a raw pointer into it dangles -
    // its slot stays as a re-fetch handle, status -> Unfetched. A Unit
    // whose read is in flight is not counted and its read lands nothing:
    // it ends Unfetched and its reading fetch answers Cancelled, unless a
    // later fetch that is not refused admits the Unit before the read
    // settles: the read then lands as it answers.
    //
    // Non-Reloadable: PHYSICAL eviction - payload memmoved out, Index
    // entry removed, surviving relOffsets adjusted. A save without an
    // intervening accessor read of the evicted (type, id) omits it; a save
    // after such a read emits a fresh empty Unit (missing-unit path).
    // No round-trip via fetch - check traits::Reloadable first if that
    // matters. ReadOnly: caller-owned bytes cannot evict - Ok with data 0.
    DNA3API Result evict(const n2io::ImageFilter* filter);

    // Lay out in declared order every unit holding a slot off its
    // position, zero every byte of a unit no field occupies, in place, and
    // reclaim waste left by edit churn:
    //   - SlotMap `ordinalToSlot` trailing kInvalidSlot tail (a
    //     `Buffer<PersistentId>::resize` shrink tombstones, never truncates).
    //   - Dead Index-slot bytes between the IndexTable's aligned end and
    //     the first payload (post-evict residue).
    //   - Orphan Pointer-target bytes left by `OptionalProxy<T>::clear`.
    //
    // Also runs inside Canonical `save()` before the hash refresh, so
    // explicit calls only matter for reclaim WITHOUT hash recompute.
    // No-op on non-Mutable backings. The base schema's reclaim, then each
    // attached extension's compact over its own units; an extension's
    // refusal stops the chain with the extensions
    // before it compacted.
    //
    // Interior tombstones (kInvalidSlot below the highest live ordinal)
    // are preserved: reclaiming them needs ordinal renumbering, which
    // invalidates externally held PersistentIds.
    //
    // A structural mutation under n2io's generation gate: a handle whose
    // bound bytes compact moved or dropped retires, as may any other into
    // a unit it edited; a compact that finds no unit to lay out and nothing
    // to reclaim moves no byte and retires none.
    //
    // Returns Result{Ok, bytesReclaimed} summed across the base and the
    // attached extensions; 0 = nothing to reclaim (zeroed padding reclaims
    // nothing) or non-Mutable.
    //
    // `info`: nullptr captures nothing and costs nothing. Otherwise it is
    // filled on every backing, a non-Mutable one included - it describes
    // the image, not the reclaim - and zeroed by a refusal. Free where the
    // base schema's reclaim ran and no attached extension may declare a
    // unit it counted; else a walk of the fragment's IndexTable entries,
    // each one the DNA schema does not declare asked of the attached
    // extensions.
    DNA3API Result compact(CompactInfo* info = nullptr);

    // Serialize to `stream`. `filter` narrows output to the Units it
    // needs and the Required ones, which it keeps unasked; nullptr emits
    // every Unit. Canonical on a Mutable backing asks it of the other Units
    // behind the clean in place alone - the residency check reads no Unit
    // there - so an entry the filter takes inside the save reads at every
    // ask and past it; on a Reloadable one the residency check asks it once
    // of each first, ahead of the Mutable twin's clean, as only the filter
    // names the Units that must be Ready.
    //
    // Residency: every written Unit must be resident - on Reloadable
    // Fragments `fetch` first; a written Unit that reads Unfetched or
    // Pending refuses the save with UnitNotResident, nothing written.
    //
    // Concurrency: save() and evict() MUST NOT run concurrently on the
    // same Fragment - save reads each Unit twice (hash, payload) and an
    // evict in between strands the write (debug assert on a kept Unit
    // going non-Ready).
    //
    // On SaveFailed the stream is left partial; caller discards it, and the
    // Units the save found Dirty are Dirty again.
    // Returns Result{Ok, bytesWritten}.
    //
    // Canonical (default) side effect on Mutable backings: each attached
    // extension's compact, then `compact()`, then refresh per-Index hashes
    // and `manifestHash`, so validate(Hash) passes without a reload and
    // two successive saves are byte-identical. The refresh covers Dirty
    // entries only: inherited hashes are unverified wire data preserved
    // verbatim (the Hash gate is opt-in), so the guarantee presumes a
    // hash-valid source. A Unit no attached extension declares rides
    // verbatim. A whole, unfiltered immutable backing holding no other
    // partition writes its live bytes when they hold no slack, no
    // non-zero padding, and no Index
    // entry carries a runtime flag (Dirty included) - they are then the canonical output; otherwise a Mutable
    // twin loads, cleans and writes them. An extension compacts only the
    // backing it wraps, never that
    // twin, so with an extension attached Canonical refuses
    // ImmutableBacking on a non-Mutable or Reloadable backing, nothing
    // written.
    //
    // Verbatim writes the live bytes untouched - no side effect, the
    // extensions unused; dirty state, slack and runtime flags persist into
    // the output, which loads normally but fails validate(Hash) until
    // cleaned. Verbatim refuses a non-null `filter` (filtering rebuilds
    // the layout) and Reloadable backings (streaming bookkeeping must not
    // reach a blob): InvalidSavePolicy - a caller bug, distinct from the
    // I/O-tier SaveFailed. A null stream is NullArgument.
    DNA3API Result save(BoundedIOStream* stream,
                        SavePolicy policy = SavePolicy::Canonical,
                        const n2io::ImageFilter* filter = nullptr);

    // The save of a const fragment: the one above wherever it writes
    // nothing into the fragment - Verbatim, and Canonical on a backing that
    // is not Mutable. Canonical on a Mutable backing, which it would clean,
    // refuses InvalidSavePolicy behind a null stream's NullArgument.
    DNA3API Result save(BoundedIOStream* stream, SavePolicy policy, const n2io::ImageFilter* filter = nullptr) const;

    // Canonicalize in place without serializing: each attached extension's
    // compact, then compact,
    // refresh hashes, strip runtime flags - exactly
    // Canonical save's side effect (save == clean + verbatim write). Where
    // it gives a Unit that is not Derived another hash - an edit, a Unit it
    // made canonical, a stale stored hash - every Derived Unit of the
    // partition is evicted, and the fragment cleaned again. After
    // Ok, !dirty(), and a handle - Buffer, entry Proxy - acquired before
    // it over a Unit it re-hashed, a Dirty one, is retired. Resident
    // Mutable backings only (ImmutableBacking otherwise, an extension's
    // refusal as it answers).
    // Returns Result{Ok, bytesReclaimed}, the extensions' reclaim and the
    // evicted Derived Units' bytes summed into the base's.
    DNA3API Result clean();

    // True when the live bytes may not be the canonical save's: an Index
    // entry's Dirty flag is set (a unit whose stored hash may not describe
    // its bytes), or, on a backing that holds one span, the bytes hold
    // slack outside the packed layout - what an evict leaves on a Mutable
    // backing, marking no unit, until a save, clean or compact. Load
    // neither marks nor clears: a canonical blob loads clean, a Verbatim
    // blob loads with its persisted Dirty flags and its slack. A Buffer
    // taken through a read-write handle marks, even only to read
    // (deliberate over-marking, the n2io Buffer contract). A Reloadable
    // backing holds each unit in a block of its own and answers by the
    // flags alone. The gate for `bytes()` and for consumers that require
    // canonical in-memory bytes.
    DNA3API bool dirty() const;

    // The live image bytes, uncleaned - a view any mutation invalidates;
    // do not retain. Byte-identical to the output of the last unfiltered
    // Canonical save when !dirty(), since that save cleans in place and
    // then writes verbatim; a filtered save writes a subset. EMPTY on a
    // Reloadable backing, which holds its manifest and each Unit in a block
    // of its own and so has no one span to view: its bytes are had by a
    // Canonical save.
    DNA3API av::ConstArrayView<char> bytes() const;

    // Load a blob holding exactly one partition; identity is discovered
    // from its manifest (`DNA::load` for N-partition blobs). Failures common
    // to every overload: NullArgument, InvalidHeader (not this build's DNA3,
    // or a caller `buffer` / `manifest` not aligned to
    // alignof(n2io::ImageHeader)),
    // CorruptManifest (IndexTable failed a structural gate - a unit extent
    // past the end of the bytes or source included),
    // NotSinglePartition (data = partition count), LoadFailed (loader/stream
    // failure, a manifest or payload this host cannot address, or a buffer /
    // manifest load onto a fragment that is no shell - the stream overload
    // replaces instead); each overload's own refusals follow.
    // Ok carries `data` = the extent of the backing this call installed:
    // the view for zero-copy, the loaded partition for the stream overload,
    // and for streaming the header and the IndexTable, padded to the Unit
    // alignment, the entries the load kept and every Unit the load admitted
    // - what a fetch of them all will hold.
    //
    // A blob whose header's file version is above `FileVersion::latest`
    // that passes every refusal of its overload is installed as stored and
    // answers NewerFileVersion: the operations that do not type units work
    // on it, a typed read finds no unit stored at a unit version this build
    // does not declare, and an edit that creates a unit creates the one
    // this build's declaration names. The zero-copy and streaming overloads
    // install any such blob; the stream overload's ordinal-counter gate
    // refuses, UnknownUnit, one holding a unit of a declared type at an
    // undeclared unit version, as `validate(OrdinalCounters)` answers it.
    //
    // TRUST BOUNDARY: load runs only the cheap manifest gates (Header +
    // IndexTable). Typed reads dereference unit-interior offsets/lengths
    // those gates do NOT cover - on bytes from an untrusted producer, run
    // `validate(Structural)` before the first typed
    // read AND before any in-place mutation or Canonical save (clean /
    // compact / structural edits and the save's padding scan walk unit
    // interiors on the same trust). This process's own saves may skip it.
    //
    // The buffer and manifest overloads install the backing on a fresh
    // shell only (a fragment holding no unit but its Required ones - never
    // authored, or evicted down to them, whose backing the load replaces -
    // whatever identity its constructor named); a fragment carrying
    // content refuses with LoadFailed, nothing changed, and so does a
    // Mutable one whose Required unit other than the identity record is
    // marked Dirty - by a setter, a Buffer accessor of the read-write
    // handle, a remap, a compact that rewrites it, or a Verbatim blob's
    // persisted mark - until a Canonical save that writes it lands or
    // `clean()` commits it. A value accessor or a const read leaves a shell, and
    // flags stamped by `Unit::setFlags` are manifest state the loads
    // replace. A streaming one refuses too while the read of a unit it
    // keeps is in flight - that alone: with no read in flight, a load the
    // owning thread issues inside a fetch()'s `cb` fired on that thread
    // replaces the backing. Each installs a backing of another kind than
    // the Mutable one a shell materialises, so the backing object cannot
    // be kept: the load replaces it, and every view or Buffer acquired
    // before it dangles afterwards.
    //
    // Zero-copy (buffer, size): ReadOnly backing over the caller's bytes,
    // which must outlive the Fragment and stay unchanged for as long as it
    // reads them - the load's gates check the bytes once, and what a typed
    // read does over bytes changed since is undefined (it may fault); bytes
    // inside storage held by the backing the load replaces (a Mutable
    // shell's own `bytes()`, the manifest or a Ready unit of a streaming
    // one) cannot outlive it, and refuse with LoadFailed;
    // read through `const Fragment&` (a read-write handle reads empty over a
    // non-Mutable backing). No filter - the IndexTable is taken verbatim;
    // the stream overload filters.
    DNA3API Result load(const char* buffer, std::size_t size);

    // Eager Mutable load - always a full replace. The stream must carry
    // exactly one partition (NotSinglePartition, `data` = the count,
    // otherwise). A never-backed shell gets a new backing; a fragment that
    // already has one - created with an identity, EMPTY, evicted, or
    // carrying content - is reloaded in place: the backing object is kept
    // and its generation advances, so every outstanding Buffer or view
    // reads as empty afterwards - re-acquire through the accessors.
    // ImmutableBacking on a backed non-Mutable fragment.
    // The ordinal-counter gate is validate(OrdinalCounters) over the
    // installed bytes - the base schema's tables, then each attached
    // extension's own:
    // OrdinalCounterBehind, CorruptUnit or UnknownUnit as that tier
    // answers; a unit of a type no attached schema declares is not
    // validated. The zero-copy and streaming overloads never assign and do
    // not run it. Either attach order holds: an extension attached before
    // the load has its tables gated by the load; one attached after it
    // reads the resident units, whose tables an explicit
    // validate(OrdinalCounters) then gates.
    // A claimed load replaces everything - content, counters and identity:
    // the fragment adopts the stream's partition identity, so inside an
    // aggregate an identity change follows detach -> load -> attach (the
    // load reads no sibling; attach checks the pair). A refused load - the
    // status names the cause - leaves the bytes and the identity as before
    // the call: a never-backed shell stays a shell; a backed fragment is
    // restored byte for byte, identity caches included, with its generation
    // advanced, so a Buffer or view held across the refused load reads as
    // empty. LoadFailed covers a stream the install cannot read.
    // `filter` is asked under the statement of the stream's own Descriptor,
    // its Required units read first, alone: so a filtered load reads them
    // twice. LOD columns not inside that Descriptor refuse UnitNotResident
    // where a verdict stands on them; over bytes stating no sets the id
    // rule keeps.
    // A load through a filter - this one, the streaming overload, DNA::load
    // and a filtered save's Mutable twin - of a partition whose entries
    // hold a Dirty unit that is not Derived leaves every Derived unit out,
    // whatever the filter says, and answers Ok: the filter may leave that
    // unit out, and with it the clean that would evict them; a load of the
    // whole partition carries the change to that clean. Deliberately
    // asymmetric: the clean decides by the hash, the load by the flag, as
    // it cannot hash a unit it does not load - a Dirty mark over unchanged
    // bytes leaves them out where a whole load and its clean keep them; the
    // safe direction, reached by Verbatim bytes alone, as Canonical bytes
    // carry no Dirty mark.
    DNA3API Result load(BoundedIOStream* stream, const n2io::ImageFilter* filter = nullptr);

    // Takes what `source` holds and leaves `source` a never-backed shell -
    // the move beside create(source)'s copy; a copy into an existing
    // fragment is save and the stream overload, and an aggregate moves a
    // member object by detach and attach, a set's content by its own
    // load(DNA*). The fragment adopts `source`'s identity
    // as the stream overload adopts its stream's. A never-backed fragment
    // created on `source`'s memory resource takes the image object itself:
    // no byte is copied, no block allocated and nothing checked - it holds
    // byte for byte what `source` held, slack and SlotMapsOwned flags
    // included. Any other - one already backed, which keeps its image
    // object for the views and Buffers acquired from it, or one on another
    // memory resource - loads `source`'s live bytes by one copy, as the
    // stream overload reloads a backed fragment: the load gates and the
    // ordinal-counter gate check them, so it answers LoadFailed - for
    // every refusal of the load gates, whichever status the stream
    // overload names it by - or what the ordinal-counter gate answers
    // (OrdinalCounterBehind, CorruptUnit, UnknownUnit) for bytes the
    // first kind takes as they are, and it holds them as a stream load
    // leaves them: packed, no SlotMapsOwned flag. NullArgument; then
    // LoadFailed for a `source` that is this fragment, is never-backed,
    // holds no Mutable backing, carries an attached extension or is held
    // by a DNA; then ImmutableBacking on a backed non-Mutable receiver. An
    // image above `FileVersion::latest` is taken or loaded as stored and
    // answers NewerFileVersion, by either path. A refusal leaves both
    // fragments' bytes and identities as before the call. A view or Buffer
    // acquired from `source` before a call that is no refusal
    // is void: where the image object moved it reads and writes the
    // receiver's image and dangles once that ends; where the bytes were
    // copied it dangles at once, as after `source`'s destruction.
    DNA3API Result load(Fragment* source);

    // Manifest-bootstrapped streaming load; payloads fetched lazily via
    // `fetch`, but for a unit of a Required type that the `manifestSize`
    // bytes hold whole, Ready when the load returns and read from `source`
    // never. Fresh shells only. `manifest` is read where it lies and must
    // stay unchanged until the call returns - by `filter` and `source`,
    // which the load calls, too: what the load reads of bytes changed
    // behind its gates is undefined. The fragment keeps a header, an
    // IndexTable and the kept entries of its own, so the bytes may be
    // released after the call - bytes of the backing the load replaces
    // included.
    //
    // `filter` applies at manifest-parse time: rejected Units never get a
    // slot, and later `fetch` calls see the filtered manifest. It is asked
    // before any Descriptor is held, so an ask standing on no LOD statement
    // refuses the load UnitNotResident, nothing installed, whether or not
    // the fragment states sets: to keep by the statement, load unfiltered,
    // fetch the Required units, then fetch or evict through the filter.
    // The no-op default `completionMutex` holds only while `source` fires
    // callbacks on the thread owning the fragment then; one firing on
    // another thread needs a real lock, or its completions race the
    // owner's fetch and evict.
    DNA3API Result load(const char* manifest,
                        std::size_t manifestSize,
                        n2io::RangedByteSource* source,
                        const n2io::ImageFilter* filter = nullptr,
                        n2io::Mutex completionMutex = {});

    // Run the gates `tiers` selects (ValidationTier, Types.h) cheap-to-
    // expensive over the base schema, then each attached extension's over
    // its own units when `tiers` selects UnitLayout, Padding or
    // OrdinalCounters (the payload gates an extension's units add to);
    // first failure short-circuits. Structure only: the n2io gates over
    // the schema plus, under IndexTable, the file version rule and, under
    // UnitLayout, the ordinal-counter ceiling and kMaxNumLODs; what the
    // data MEANS is dna3algo::validate's tier.
    // `filter` is the selector load, fetch and evict take, so a streaming
    // integrator gates the LODs it fetched with the filter it fetched
    // them with; the payload gates check the Units of this partition a
    // load through it keeps (null: every one) - those it names and the
    // Required Units. Header and IndexTable check the manifest whole, Hash
    // the checked Units' payload hashes beside the manifest hash, the
    // UnitLayout ceilings their Unit only when checked, and
    // OrdinalCounters the named key columns against the metadata Unit.
    // Streaming backings: the n2io Header and IndexTable gates ran on the
    // wire manifest at load and pass here; Hash validates the per-Unit
    // payload hashes; the Units of a Required type `filter` does not name
    // are checked by UnitLayout, Padding and Hash when one of them is Ready
    // in the one set of Units the validate fixes ahead of its first gate -
    // one of them not Ready then is UnitNotResident - and passed otherwise:
    // a Unit is in that set when it is Ready as the walk forming the set
    // reaches its entry; one landing later is the next validate's.
    // The file version rule, on every backing, ahead of the payload gates
    // and whatever `filter` names: a unit of this partition whose type the
    // base schema or an attached extension declares is stored at the unit
    // version the header's file version selects (MixedFileVersions); a
    // file version above `FileVersion::latest` selects by declarations
    // this build does not hold: no unit of such a file is held to a unit
    // version. The refusal of an attached extension's schema walk, asked
    // at any file version for a type the base schema lacks, is the
    // verdict. The declared-bits rule beside it: an entry of a (type,
    // version) a walked schema declares carries the bits of
    // n2io::kDeclaredFlagsMask exactly as that declaration states them
    // (CorruptManifest). No load runs either.
    // Returns Result{Ok, 0}; failure carries the gate that fired:
    // InvalidHeader, CorruptManifest (IndexTable or Hash), CorruptUnit
    // (UnitLayout; OrdinalCounters for a counter array or key column
    // unreadable within its unit or overlapping the unit's struct prefix),
    // PaddingNotZero (Padding),
    // OrdinalCounterBehind (OrdinalCounters: a kept own-tagged id at or
    // past, or without, its kind's cell), UnknownUnit (OrdinalCounters),
    // UnitNotResident (a payload gate over a checked Unit of a streaming
    // backing not Ready; OrdinalCounters over its metadata Unit not
    // Ready).
    DNA3API Result validate(ValidationTier tiers = ValidationTier::All, const n2io::ImageFilter* filter = nullptr) const;

    // Reassign the identity tuple, rewriting every reference to the old
    // identity inside this image: ImageHeader.databaseId, every Index
    // entry's (assetId, fragmentId), every stored PersistentId (id tables
    // AND cross-reference arrays) - the base schema's, then each attached
    // extension's own - and the
    // ReadWriteImage tracking values for later unit insertions. References
    // to OTHER fragments stay untouched. One atomic walk across the base
    // and every attached extension; to change a subset, pass current
    // values for the rest.
    //
    // A fragment a DNA holds keeps its databaseId: another one refuses, and
    // detach -> remap -> attach moves it. The verdict reads this fragment
    // alone, no sibling. Two limits follow: a held fragment's
    // remap onto a sibling's (assetId, fragmentId) is not checked, keeping
    // the pairs distinct stays the caller's; and one that took another
    // databaseId through a load is held to that one, the remap back
    // refused until it is detached.
    //
    // A claimed remap advances the image generation like any structural
    // mutation: held views and Buffers read as empty afterwards. Re-acquire
    // through the accessors.
    //
    // An ObjectType value stored as data (PartMembersUnit.objectTypes) is
    // a kind, not identity, and an AssetId stored as data
    // (CompositionIdTableUnit.memberAssetIds) a plain number: remap moves
    // the identity triple and leaves both as they are.
    //
    // Returns Result{Ok, N} (N = PersistentIds restamped; 0 when nothing
    // carried the old triple), or - fragment untouched - one of:
    // Result{RemapFailed, 0} on a non-Mutable backing, another databaseId
    // while a DNA holds the fragment, an asset/fragment id past the 24-bit
    // wire identity fields, or an identity collapse (an
    // Index entry outside the old pair already carries the new pair with
    // the same type, version and id, or an id table - of the base schema
    // or of an attached extension - stores a PersistentId outside the old
    // triple that already carries the new one: once this fragment's own
    // ids are retagged onto that triple they are indistinguishable from
    // it, and one ordinal names two objects);
    // Result{CorruptUnit, 0} when a key column validated for that collapse
    // cannot be read within its unit;
    // Result{UnknownUnit, N} when N Index entries are of units neither the
    // base schema nor an attached extension declares and that carry no
    // n2io::flags::Derived: retagging them without rewriting their ids
    // would split identity. Where every such unit carries it, every Derived
    // unit of the partition is evicted behind the refusals above and before
    // the first write; a later refusal restores them. The identity remap
    // (the triple the fragment holds) evicts nothing.
    DNA3API Result remap(n2io::DatabaseId newDatabaseId, n2io::AssetId newAssetId, n2io::FragmentId newFragmentId);

    // Release the registered source. Reloadable Fragments can no longer
    // fetch (Ready bytes stay; a later fetch() with a Unit to read answers
    // Refused). No-op on non-Reloadable; traits::Reloadable is a
    // construction-time bit and stays set.
    //
    // Does NOT wait for in-flight async reads.
    DNA3API void release();

    // `sink->visit(unit)` once per kept Unit. Yielded handles are READ-ONLY
    // (setFlags refuses; stamp through the non-const `unit()` lookup) and
    // stay valid while this Fragment outlives them and no structural
    // mutation invalidates the IndexTable slot. A handle carries the
    // `flags::Unknown` overlay when neither the base schema nor an attached
    // extension declares its (type, version): such a resident unit refuses
    // remap, the reference edit walk and dna3algo::Remove with the forms
    // that run it (UnknownUnit); one an attached extension declares is
    // remapped and reference-edited through the extension. The dna3algo
    // value edits - the coordinate system and measure conversions,
    // transformRig, reparent, JointTransforms::commit and their passes -
    // edit the units the base schema declares and leave every other unit
    // as stored, whether or not an extension declaring it is attached; the
    // ones no schema declares are the Units listed under an
    // n2io::UnitFlagsFilter selecting flags::Unknown.
    // Under a `filter`, the Units it keeps
    // alone, asked as fetch asks it. A refused walk - a null sink, or
    // `filter` answering over a statement not held - is false, nothing
    // visited.
    DNA3API bool enumerate(n2io::Enumerator* sink, const n2io::ImageFilter* filter = nullptr) const;

    // Sum of the payload bytes of the Ready Units - what a reader can read -
    // excluding the always-resident manifest (header + IndexTable). A Unit
    // whose read is in flight counts nothing until it lands.
    DNA3API std::uint64_t residentSize() const;

    // IndexTable entry `(type, unitId)` in this partition through the
    // table's version-agnostic lookup - one bisection to the type's span;
    // empty (`!unit`) on a miss and on version twins of the coordinate (a
    // caller wanting a twin names its version); never fetches. The handle carries
    // the entry's stored flags alone - the `flags::Unknown` overlay is the
    // enumeration's. The non-const handle stamps flags via `Unit::setFlags`;
    // the const handle refuses them - const-ness never escalates to an
    // IndexTable write.
    DNA3API n2io::Unit unit(n2io::UnitType type, n2io::UnitId unitId);
    DNA3API n2io::Unit unit(n2io::UnitType type, n2io::UnitId unitId) const;
    // Reads only: a caller stamping flags takes unit(type, unitId).
    DNA3API n2io::Unit unit(n2io::UnitKey key) const;  // exact (type, version, id); empty on a miss

    // max(UnitId) + 1 over every unit but FragmentMetadataUnit, gaps
    // included, saturating at UINT32_MAX (a unit at the id ceiling is still
    // enumerable). Empty fragment = 0. A unit at chunk 5 makes this 6 - the DECLARED rig
    // property is `descriptor().numLODs()`.
    DNA3API std::uint32_t unitIdSpan() const;

    // Create exactly the units `units` name, as one unit insertion - the
    // engine's list form: all or none, whatever the list order. Every key's
    // `version` is `fileVersion()`, the file version its declaration is
    // resolved against; a key at another is UnknownUnit before anything
    // else, the list as given. The list is the caller's writable: the
    // fragment sorts it into the engine's table order (`n2io::sortUnitKeys`
    // under the base schema; an attached extension's keys keep their
    // type's place by their raw triple, that extension's table order) and
    // compacts a base unit named twice to one key - an extension's named
    // twice is a Collision - with `data` = the compacted length = units
    // created and the tail past it unspecified; a refusal checked after
    // the sort (every code but ImmutableBacking and the version check)
    // leaves the list so, its compacted length unreported. For an author
    // that knows its units ahead of writing; every accessor creates its
    // unit on first touch otherwise. A list is one schema's - the base's
    // or one attached extension's: each dispatcher answers a list whole
    // or not at all, so one naming two schemas' units is UnknownUnit, as
    // is one naming a unit no attached schema declares; Collision when
    // one is held already, ImmutableBacking on a non-Mutable backing,
    // Unaddressable when the store cannot grow to them; a refusal creates
    // nothing.
    DNA3API Result insert(av::ArrayView<n2io::UnitKey> units);

    // The set form, symmetric with fetch / evict: every unit the schema
    // declares that the fragment does not hold at any version and `filter`
    // admits (nullptr admits all) - a Partitioned unit at each chunk whose
    // set (LODSets) holds a LOD, a Singleton once - through the list form;
    // the filter sees the UnitVersion the file version selects. Nothing is
    // stamped: a fresh fragment's descriptor states its LOD sets first
    // (`dna3algo::setLODRanges`); a fragment stating none names nothing;
    // LOD columns not within the descriptor's bytes (an ungated load's
    // forged descriptor) are CorruptUnit before any walk, nothing created;
    // `filter` asked over sets not held is UnitNotResident, nothing
    // created. The chunks walked are those the spans column states, bounded
    // by the descriptor's bytes alone. Every unit held is a unit every later
    // edit behind it moves, so an author names the units it will fill.
    DNA3API Result insert(const n2io::ImageFilter* filter);

    // evict(filter) over the list: every resident unit of this partition
    // whose (type, id) `units` name (a fragment holds one version per
    // coordinate; `version` is not consulted). Allocation-free. `data` =
    // units evicted.
    DNA3API Result evict(av::ConstArrayView<n2io::UnitKey> units);

    DNA3API n2io::DatabaseId databaseId() const;
    DNA3API n2io::AssetId assetId() const;
    DNA3API n2io::FragmentId fragmentId() const;

    // Backing properties fixed at construction.
    DNA3API n2io::FlagsType traits() const;

    // FIRST-TOUCH MATERIALIZATION: on a fresh shell the first accessor
    // call - const included - authors the empty ReadWriteImage backing. Two
    // threads racing that touch race the installation; materialize on one
    // thread before sharing. Afterwards the backing's contract applies
    // (n2io::ResidentImage): on a ReadOnlyImage and a ReadWriteImage alike,
    // threads may read one fragment at once through its const accessors,
    // each through views and handles of its own, while no thread calls a
    // non-const one - a ReadWrite view marks its unit Dirty on
    // acquisition, so a thread that only reads through one edits. A
    // streaming fragment has one owning thread at a time, which alone calls
    // its load, fetch, evict, release and destruction; ownership moves only
    // to a thread ordered after the owner's last such call (one it starts
    // or wakes, and joins or waits on to take ownership back), and its
    // MemoryResource then takes back on the new owner blocks it gave on
    // the last. A DNA has one owning thread at a time too and moves across
    // such a hand-over together with every fragment it holds: under the
    // no-op mutex the receiving thread then calls every member the owner
    // may call. Whatever the mutex, calls reaching one MemoryResource or
    // one source run on several threads at once - fragments sharing it
    // owned apart, or a call allocating from the resource (a load, a save)
    // beside a fetch, an evict or a destruction - only where it takes
    // concurrent calls. While a fragment is owned away from its DNA's
    // thread, its owner does not load it, as `find` on the DNA's thread
    // reads its backing, and the DNA's thread does not detach it. A
    // streaming fragment loaded with a real `completionMutex` lets other
    // threads read its Ready Units through the typed accessors naming
    // them, each through views and handles of its own, while the owner
    // fetches and evicts OTHER Units and reads complete, and a Unit is
    // evicted only while no other thread reads it. Under the no-op mutex
    // the owning thread alone reads it, and the DNA's thread calls only
    // `fragments()` and `find` on the DNA while one of its fragments is
    // away. An accessor's `unitId` is a chunk of the descriptor's LOD sets.
    DNA3API Descriptor<ReadWrite> descriptor();
    DNA3API Descriptor<ReadOnly> descriptor() const;

    DNA3API Joints<ReadWrite> joints(std::uint32_t unitId);
    DNA3API Joints<ReadOnly> joints(std::uint32_t unitId) const;

    DNA3API RawControls<ReadWrite> rawControls(std::uint32_t unitId);
    DNA3API RawControls<ReadOnly> rawControls(std::uint32_t unitId) const;

    DNA3API GUIControls<ReadWrite> guiControls(std::uint32_t unitId);
    DNA3API GUIControls<ReadOnly> guiControls(std::uint32_t unitId) const;

    DNA3API GUIs<ReadWrite> guis();
    DNA3API GUIs<ReadOnly> guis() const;
    DNA3API GUIToRawMappings<ReadWrite> guiToRawMappings(std::uint32_t unitId);
    DNA3API GUIToRawMappings<ReadOnly> guiToRawMappings(std::uint32_t unitId) const;

    DNA3API BlendShapeChannels<ReadWrite> blendShapeChannels(std::uint32_t unitId);
    DNA3API BlendShapeChannels<ReadOnly> blendShapeChannels(std::uint32_t unitId) const;

    DNA3API MeshBlendShapeChannelMappings<ReadWrite> meshBlendShapeChannelMappings(std::uint32_t unitId);
    DNA3API MeshBlendShapeChannelMappings<ReadOnly> meshBlendShapeChannelMappings(std::uint32_t unitId) const;

    DNA3API AnimatedMaps<ReadWrite> animatedMaps(std::uint32_t unitId);
    DNA3API AnimatedMaps<ReadOnly> animatedMaps(std::uint32_t unitId) const;

    DNA3API AnimatedMapMappings<ReadWrite> animatedMapMappings(std::uint32_t unitId);
    DNA3API AnimatedMapMappings<ReadOnly> animatedMapMappings(std::uint32_t unitId) const;

    DNA3API Expressions<ReadWrite> expressions();
    DNA3API Expressions<ReadOnly> expressions() const;

    DNA3API ExpressionPhases<ReadWrite> expressionPhases();
    DNA3API ExpressionPhases<ReadOnly> expressionPhases() const;

    DNA3API SplitJoints<ReadWrite> splitJoints();
    DNA3API SplitJoints<ReadOnly> splitJoints() const;

    DNA3API PSDDefinitions<ReadWrite> psdDefinitions();
    DNA3API PSDDefinitions<ReadOnly> psdDefinitions() const;

    DNA3API PSDControls<ReadWrite> psdControls(std::uint32_t unitId);
    DNA3API PSDControls<ReadOnly> psdControls(std::uint32_t unitId) const;

    DNA3API DeltaGroups<ReadWrite> deltaGroups();
    DNA3API DeltaGroups<ReadOnly> deltaGroups() const;

    DNA3API DeltaBlocks<ReadWrite> deltaBlocks(std::uint32_t unitId);
    DNA3API DeltaBlocks<ReadOnly> deltaBlocks(std::uint32_t unitId) const;

    DNA3API Meshes<ReadWrite> meshes(std::uint32_t unitId);
    DNA3API Meshes<ReadOnly> meshes(std::uint32_t unitId) const;

    DNA3API MeshGeometries<ReadWrite> meshGeometries(std::uint32_t unitId);
    DNA3API MeshGeometries<ReadOnly> meshGeometries(std::uint32_t unitId) const;

    DNA3API MeshSkins<ReadWrite> meshSkins(std::uint32_t unitId);
    DNA3API MeshSkins<ReadOnly> meshSkins(std::uint32_t unitId) const;

    DNA3API BlendShapeTargets<ReadWrite> blendShapeTargets(std::uint32_t unitId);
    DNA3API BlendShapeTargets<ReadOnly> blendShapeTargets(std::uint32_t unitId) const;

    DNA3API JointVisualMetadata<ReadWrite> jointVisualMetadata(std::uint32_t unitId);
    DNA3API JointVisualMetadata<ReadOnly> jointVisualMetadata(std::uint32_t unitId) const;
    DNA3API JointSymmetries<ReadWrite> jointSymmetries(std::uint32_t unitId);
    DNA3API JointSymmetries<ReadOnly> jointSymmetries(std::uint32_t unitId) const;

    DNA3API ExpressionPhaseMeshDeformations<ReadWrite> expressionPhaseMeshDeformations(std::uint32_t unitId);
    DNA3API ExpressionPhaseMeshDeformations<ReadOnly> expressionPhaseMeshDeformations(std::uint32_t unitId) const;

    DNA3API MeshSymmetries<ReadWrite> meshSymmetries(std::uint32_t unitId);
    DNA3API MeshSymmetries<ReadOnly> meshSymmetries(std::uint32_t unitId) const;

    DNA3API SplitMaps<ReadWrite> splitMaps();
    DNA3API SplitMaps<ReadOnly> splitMaps() const;

    DNA3API SplitMapMasks<ReadWrite> splitMapMasks(std::uint32_t unitId);
    DNA3API SplitMapMasks<ReadOnly> splitMapMasks(std::uint32_t unitId) const;

    DNA3API TextureMapTypes<ReadWrite> textureMapTypes();
    DNA3API TextureMapTypes<ReadOnly> textureMapTypes() const;
    DNA3API TextureMaps<ReadWrite> textureMaps();
    DNA3API TextureMaps<ReadOnly> textureMaps() const;
    DNA3API TextureMasks<ReadWrite> textureMasks();
    DNA3API TextureMasks<ReadOnly> textureMasks() const;
    DNA3API Shaders<ReadWrite> shaders();
    DNA3API Shaders<ReadOnly> shaders() const;
    DNA3API UVSets<ReadWrite> uvSets();
    DNA3API UVSets<ReadOnly> uvSets() const;
    DNA3API Parts<ReadWrite> parts();
    DNA3API Parts<ReadOnly> parts() const;
    DNA3API PartMembers<ReadWrite> partMembers();
    DNA3API PartMembers<ReadOnly> partMembers() const;
    DNA3API PartMemberRoles<ReadWrite> partMemberRoles();
    DNA3API PartMemberRoles<ReadOnly> partMemberRoles() const;
    DNA3API Compositions<ReadWrite> compositions();
    DNA3API Compositions<ReadOnly> compositions() const;
    DNA3API ExternalObjects<ReadWrite> externalObjects();
    DNA3API ExternalObjects<ReadOnly> externalObjects() const;
    DNA3API Vocabularies<ReadWrite> vocabularies();
    DNA3API Vocabularies<ReadOnly> vocabularies() const;
    DNA3API PartTypes<ReadWrite> partTypes();
    DNA3API PartTypes<ReadOnly> partTypes() const;
    DNA3API PartRoles<ReadWrite> partRoles();
    DNA3API PartRoles<ReadOnly> partRoles() const;
    DNA3API MeshShaderAssignments<ReadWrite> meshShaderAssignments(std::uint32_t unitId);
    DNA3API MeshShaderAssignments<ReadOnly> meshShaderAssignments(std::uint32_t unitId) const;

    DNA3API Twists<ReadWrite> twists(std::uint32_t unitId);
    DNA3API Twists<ReadOnly> twists(std::uint32_t unitId) const;
    DNA3API Swings<ReadWrite> swings(std::uint32_t unitId);
    DNA3API Swings<ReadOnly> swings(std::uint32_t unitId) const;
    DNA3API TransformConstraints<ReadWrite> transformConstraints(std::uint32_t unitId);
    DNA3API TransformConstraints<ReadOnly> transformConstraints(std::uint32_t unitId) const;
    DNA3API DirectionConstraints<ReadWrite> directionConstraints(std::uint32_t unitId);
    DNA3API DirectionConstraints<ReadOnly> directionConstraints(std::uint32_t unitId) const;
    DNA3API RBFSolvers<ReadWrite> rbfSolvers(std::uint32_t unitId);
    DNA3API RBFSolvers<ReadOnly> rbfSolvers(std::uint32_t unitId) const;
    DNA3API RBFPoses<ReadWrite> rbfPoses(std::uint32_t unitId);
    DNA3API RBFPoses<ReadOnly> rbfPoses(std::uint32_t unitId) const;
    DNA3API RBFControls<ReadWrite> rbfControls(std::uint32_t unitId);
    DNA3API RBFControls<ReadOnly> rbfControls(std::uint32_t unitId) const;
    DNA3API MLControls<ReadWrite> mlControls(std::uint32_t unitId);
    DNA3API MLControls<ReadOnly> mlControls(std::uint32_t unitId) const;
    DNA3API ExtensionControls<ReadWrite> extensionControls(std::uint32_t unitId);
    DNA3API ExtensionControls<ReadOnly> extensionControls(std::uint32_t unitId) const;
    DNA3API MLNetworks<ReadWrite> mlNetworks(std::uint32_t unitId);
    DNA3API MLNetworks<ReadOnly> mlNetworks(std::uint32_t unitId) const;
    DNA3API MLGathers<ReadWrite> mlGathers(std::uint32_t unitId);
    DNA3API MLGathers<ReadOnly> mlGathers(std::uint32_t unitId) const;
    DNA3API MLWeightedSums<ReadWrite> mlWeightedSums(std::uint32_t unitId);
    DNA3API MLWeightedSums<ReadOnly> mlWeightedSums(std::uint32_t unitId) const;
    DNA3API MLControlScatters<ReadWrite> mlControlScatters(std::uint32_t unitId);
    DNA3API MLControlScatters<ReadOnly> mlControlScatters(std::uint32_t unitId) const;
    DNA3API MLTransformScatters<ReadWrite> mlTransformScatters(std::uint32_t unitId);
    DNA3API MLTransformScatters<ReadOnly> mlTransformScatters(std::uint32_t unitId) const;
    DNA3API MLGraphs<ReadWrite> mlGraphs();
    DNA3API MLGraphs<ReadOnly> mlGraphs() const;
    DNA3API MLOperations<ReadWrite> mlOperations(std::uint32_t unitId);
    DNA3API MLOperations<ReadOnly> mlOperations(std::uint32_t unitId) const;
    DNA3API MeshRegions<ReadWrite> meshRegions(std::uint32_t unitId);
    DNA3API MeshRegions<ReadOnly> meshRegions(std::uint32_t unitId) const;
    DNA3API MixRegions<ReadWrite> mixRegions(std::uint32_t unitId);
    DNA3API MixRegions<ReadOnly> mixRegions(std::uint32_t unitId) const;
    DNA3API MixRegionSets<ReadWrite> mixRegionSets();
    DNA3API MixRegionSets<ReadOnly> mixRegionSets() const;
    DNA3API SkinTransfers<ReadWrite> skinTransfers(std::uint32_t unitId);
    DNA3API SkinTransfers<ReadOnly> skinTransfers(std::uint32_t unitId) const;

    // The underlying `n2io::ResidentImage*` is reached only through the
    // author tier (`dna3::ext::image(frag)`, dna3/Backing.h). Extensions
    // that create or grow Units go through an extension wrapper, whose
    // installed dispatcher makes onUnitsMissing / onResize fire for
    // their UnitTypes; free-function callers on the raw image get neither
    // auto-insert nor the resize cascade.

private:
    // DNA needs the Image* for cross-fragment lookups; Backing is the
    // author tier's only way into pImpl.
    friend class DNA;
    friend struct ext::Backing;

    struct Impl;
    ScopedPtr<Impl, PolyAllocatorDestroy<Impl>> pImpl;
};

}  // namespace dna3

namespace pma {

// The constructor is private, so makeScoped<dna3::Fragment> must go
// through the static factories.
template<>
struct DefaultInstanceCreator<dna3::Fragment> {
    using type = FactoryCreate<dna3::Fragment>;
};

template<>
struct DefaultInstanceDestroyer<dna3::Fragment> {
    using type = FactoryDestroy<dna3::Fragment>;
};

}  // namespace pma
