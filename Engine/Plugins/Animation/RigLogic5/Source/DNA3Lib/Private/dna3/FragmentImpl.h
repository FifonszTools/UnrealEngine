// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Private: the Fragment pImpl layout. Not installed.

#include "dna3/Backing.h"
#include "dna3/DNA.h"
#include "dna3/Fragment.h"
#include "dna3/Schema.h"
#include "dna3/TypeDefs.h"
#include "dna3/Types.h"

#include <n2io/Checkpoint.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/Utils.h>

#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

namespace dna3 {

class ChangedPartitions;

inline ext::ExtensionDispatch& extensionOf(n2io::SchemaDispatch& dispatch) {
    return static_cast<ext::ExtensionDispatch&>(dispatch);
}

// `fn` over the attached extensions in attach order; the first refusal is
// the verdict.
template<class TFn>
Result driveExtensions(const n2io::ResidentImage* image, TFn fn) {
    class Drive final : public n2io::SchemaDispatchSink {
    public:
        explicit Drive(TFn fn_) :
            fn{fn_} {
        }

        bool visit(n2io::SchemaDispatch* dispatch) override {
            result = fn(extensionOf(*dispatch));
            return static_cast<bool>(result);
        }

        TFn fn;
        Result result{Status::Ok, 0u};
    };
    Drive drive{fn};
    image->enumerateSchemaDispatches(&drive);
    return drive.result;
}

namespace impl {
enum class Pass : std::uint8_t;
}

template<class TVisitor>
using BasePass = Result (*)(const Fragment&, TVisitor&, const n2io::ImageFilter*, impl::Pass);

// A read over the base schema's admitted units through `basePass` as
// `pass`, then every attached extension while the visitor keeps walking,
// past a skipped unit too; the verdict keeps a stop's Cancelled. The
// skipped count is the base pass's, the scan that skipped the units: an
// extension's later scan counts fewer once a fetch completes between
// them. Inline: under gcc 11 -O3 a frame of its own costs a resident read
// more than this fold does.
template<class TVisitor>
inline Result readThroughExtensions(const Fragment& f,
                                    TVisitor& sink,
                                    const n2io::ImageFilter* filter,
                                    BasePass<TVisitor> basePass,
                                    impl::Pass pass) {
    const Result base = basePass(f, sink, filter, pass);
    if (base.status != Status::Ok && base.status != Status::UnitNotResident) {
        return base;
    }
    const Result driven = driveExtensions(ext::image(&f), [&sink, filter](ext::ExtensionDispatch& extension) {
        const Result one = extension.introspect(&sink, filter);
        return one.status == Status::UnitNotResident ? Result{} : one;
    });
    return driven.status == Status::Ok          ? base
           : driven.status == Status::Cancelled ? Result{Status::Cancelled, base.data}
                                                : driven;
}

// The read over the DNA's loaded fragments in order: a stop ends the walk
// across fragments, the skipped counts sum.
template<class TVisitor>
Result readAcrossFragments(const DNA& dna,
                           TVisitor& sink,
                           const n2io::ImageFilter* filter,
                           BasePass<TVisitor> basePass,
                           impl::Pass pass) {
    n2io::SizeType skipped = 0u;
    // A fragment refusing for a statement it does not hold skips no unit
    // it counts: the refusal stands whatever the count.
    bool notResident = false;
    const auto fragments = dna.fragments();
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        const Result one = readThroughExtensions(*fragments[i], sink, filter, basePass, pass);
        if (one.status == Status::Cancelled) {
            return Result{Status::Cancelled, skipped + one.data};
        }
        if (one.status == Status::UnitNotResident) {
            skipped += one.data;
            notResident = true;
            continue;
        }
        if (one.status != Status::Ok) {
            return one;
        }
    }
    return notResident ? Result{Status::UnitNotResident, skipped} : Result{};
}

// Type-erased over the concrete ResidentImage kind; the pma dynamic
// destroyer is a POD {function pointer, memRes} pair, no heap allocation.
using ScopedImagePtr = pma::ScopedPtr<n2io::ResidentImage, PolyAllocatorDynamicDestroy<n2io::ResidentImage>>;

// Binds the concrete TImage statically so destruction dispatches through
// PolyAllocator<TImage>.
template<class TImage>
inline ScopedImagePtr makeScopedImage(TImage* ptr, MemoryResource* memRes) {
    return ScopedImagePtr{ptr, PolyAllocatorDynamicDestroy<n2io::ResidentImage>::bound<TImage>(memRes)};
}

struct Fragment::Impl {
    using Checkpoint = n2io::impl::ImageCheckpoint<PolyAllocator<char>>;

    MemoryResource* memRes;
    // Null until the first touch authors it or a content load installs it.
    // Read through `image()`; `install` alone assigns it (`create` - called
    // directly or by `image()`'s first touch - and the shell loads go
    // through it), the stream load's refusal over a never-backed shell
    // resets it and the load of another fragment moves it from its source,
    // resets its source's or, refused over a shell that authored a backing
    // to load into, its own; `empty()` and the branch of a load
    // (never-backed shell vs backed object) null-test it.
    ScopedImagePtr pImage;
    // A dispatcher this fragment installed: one `attachExtensionsOf`
    // carried, the fragment's for its life, or one a wrapper's attach found
    // no dispatcher of its delta for, gone with the last wrapper standing on
    // it. A dispatcher installed by hand has none.
    struct Attachment {
        ext::ExtensionDispatch::Owned dispatch;
        std::size_t wrappers;
        bool carried;
    };

    // Uninstalled and freed ahead of the image.
    pma::Vector<Attachment> attached;
    // A DNA holds this fragment. DNA alone writes it, on the fragment it
    // takes into its list (true) or hands back from detach (false); remap
    // reads it past its Mutable check alone, the load of another fragment
    // on its source, and an edit of a Mutable backing excludes every other
    // call on its fragment, those two included.
    bool held{false};

    Impl(ScopedImagePtr image_, MemoryResource* memRes_) :
        memRes{memRes_},
        pImage{std::move(image_)},
        attached{pma::PolyAllocator<Attachment>{memRes_}} {
    }

    ~Impl();

    // Whether the buffer and manifest loads may replace the backing.
    // Null-tests pImage raw: probing through image() would materialize.
    bool replaceable() const;

    // Whether [bytes, bytes + size) reaches into storage the backing holds,
    // which the install of another backing frees: the span a Mutable
    // backing hands out as `bytes()`, the manifest's block and each Ready
    // unit's block of a streaming one. A ReadOnly backing holds none.
    bool aliases(const char* bytes, std::size_t size) const;

    // Authors the empty mutable backing on first touch, so nothing is
    // allocated until intent is known (a content load installs the loaded
    // image instead). First touch counts as mutation.
    n2io::ResidentImage* image();

    // Replaces the backing, carrying the installed dispatcher chain over to
    // the new image in install order: the registry of attached extensions
    // outlives the backing.
    void install(ScopedImagePtr image_);

    // Whether any extension is attached.
    bool hasExtensions() const;

    // Whether every dispatcher on the image is one `attached` holds with no
    // wrapper standing on it.
    bool ownsExtensions() const;

    // The replace branch of a load over a Mutable backing: the image
    // object is kept and takes `databaseId` and, through `filter`, the
    // partition (`assetId`, `fragmentId`) of `stream` - the n2io load into
    // the same object, the ordinal source re-registered - and the
    // ordinal-counter gate checks it. A refusal restores the bytes and the
    // identity caches as before the call, the generation advanced.
    // `checkpoint` captures the image ahead of the load. A filter is asked
    // under the sets of requiredOf and the declarations of the extensions
    // attached to `owner`, the fragment this backs (null where `filter`
    // is); UnitNotResident where a verdict stood on sets not held.
    template<class TStream>
    Result reload(n2io::DatabaseId databaseId,
                  n2io::AssetId assetId,
                  n2io::FragmentId fragmentId,
                  TStream* stream,
                  const ChangedPartitions& changed,
                  const n2io::ImageFilter* filter,
                  const Fragment* owner,
                  Checkpoint& checkpoint);

    // The refusals of `take` that read no byte: LoadFailed where `giving`
    // is never-backed or holds no Mutable backing, then ImmutableBacking
    // where this fragment is backed and not Mutable.
    Result requireTakeable(const Impl& giving) const;

    // The live bytes of a `giving` that `requireTakeable` passed, reloaded
    // under `giving`'s identity and `checkpoint`. `giving` keeps
    // its image, the caller's to release once nothing refuses. A
    // never-backed fragment authors the backing it loads into and frees it
    // on a refusal.
    Result take(const Impl& giving, Checkpoint& checkpoint);

    // Authors the Mutable backing; cannot fail (the bool shape the load
    // forms share).
    bool create(n2io::DatabaseId databaseId, n2io::AssetId assetId, n2io::FragmentId fragmentId);

    // The EMPTY mutable backing, authored in place on the installed image:
    // header stamped with its databaseId, the ordinal source registered,
    // the next-ordinal cells pre-sized at 0 - a fresh shell's shape.
    void authorEmpty();

    // Zero-copy backing over the caller's bytes; cannot fail. The caller
    // gates the manifest and resolves (assetId, fragmentId) ahead of every
    // load form.
    bool load(n2io::DatabaseId databaseId,
              n2io::AssetId assetId,
              n2io::FragmentId fragmentId,
              const char* buffer,
              std::size_t size);

    // Eager Mutable backing for a never-backed shell (a backed fragment
    // reloads its image in place); LoadFailed on a refusing source,
    // UnitNotResident where a filter's verdict stood on sets not held, the
    // shell left never-backed. The caller runs the ordinal-counter gate over
    // the installed bytes.
    Status load(n2io::DatabaseId databaseId,
                n2io::AssetId assetId,
                n2io::FragmentId fragmentId,
                BoundedIOStream* stream,
                const ChangedPartitions& changed,
                const n2io::ImageFilter* filter);

    // Streaming backing; LoadFailed on a refusing source, UnitNotResident
    // where a filter's answer stood on no statement, nothing installed.
    Status load(n2io::DatabaseId databaseId,
                n2io::AssetId assetId,
                n2io::FragmentId fragmentId,
                const char* manifest,
                std::size_t manifestSize,
                n2io::RangedByteSource* source,
                const ChangedPartitions& changed,
                const n2io::ImageFilter* filter,
                n2io::Mutex completionMutex);

    // The mutable loads' gate over the installed bytes: the base schema's
    // OrdinalCounters scope, then each attached extension's; first refusal
    // answers.
    Result validateOrdinalCounters() const;

    // The base schema's conversion then each attached extension's, on the
    // installed Mutable image, under the caller's checkpoint.
    Result convert(FileVersion target);

    // Each attached extension's compact; `data` sums their reclaim.
    Result compactExtensions();

    // A dispatcher of every extension attached to `source` installed on
    // `target` in `source`'s install order, `target`'s own for its life;
    // false when an extension yields none, those ahead of it left
    // installed: the caller ends `target`.
    static bool attachExtensionsOf(const Fragment& source, Fragment* target);

    // A ReadOnly fragment over the bytes the backing of `source` views -
    // one neither Mutable nor Reloadable - under `source`'s attached
    // extensions; null when an extension yields no dispatcher.
    static Fragment* viewOf(const Fragment& source, MemoryResource* memRes_);

    // A fragment of `memRes_` holding the Required units alone of the
    // partition (`assetId`, `fragmentId`) of `stream`, read from its start
    // by the n2io load the eager loads run: what a filtered eager load forms
    // its filter's context from ahead of its keep pass, held until that load
    // ends - the fragment loaded into holds no sets of the stream's
    // bytes yet. Its context is Unread where its Descriptor's LOD columns lie
    // outside it. Null where the stream refuses. The image is never edited,
    // so it holds no ordinal source.
    template<class TStream>
    static ScopedPtr<Fragment, FactoryDestroy<Fragment>> requiredOf(n2io::DatabaseId databaseId,
                                                                    n2io::AssetId assetId,
                                                                    n2io::FragmentId fragmentId,
                                                                    TStream* stream,
                                                                    MemoryResource* memRes_);
};

// The header gate refuses another generation, and that is the only refusal
// of a file below the floor: a floor above its generation's first file
// version needs the loads to refuse the file versions between the two, and a
// floor of another generation than `latest` is a floor no load reaches.
static_assert(n2io::low16(static_cast<n2io::VersionType>(FileVersion::minSupported)) == 0u,
              "a file below FileVersion::minSupported must be refused at load");
static_assert(n2io::high16(static_cast<n2io::VersionType>(FileVersion::minSupported)) ==
                  n2io::high16(static_cast<n2io::VersionType>(FileVersion::latest)),
              "a file from FileVersion::minSupported to FileVersion::latest must load");

// The answer of a load that installed an image whose header holds the file
// version `stored`.
inline Result loadVerdict(n2io::VersionType stored, n2io::SizeType installed) {
    if (stored > static_cast<n2io::VersionType>(FileVersion::latest)) {
        return Result{Status::NewerFileVersion, stored};
    }
    if (stored < static_cast<n2io::VersionType>(FileVersion::latest)) {
        return Result{Status::OlderFileVersion, stored};
    }
    return Result{Status::Ok, installed};
}

// The answer of a set of loads, `folded` so far, after one more answering
// `taken`, both installed; Ok keeps `folded`'s data.
inline Result foldLoadVerdict(const Result& folded, const Result& taken) {
    if (taken.status == Status::NewerFileVersion) {
        return folded.status == Status::NewerFileVersion && folded.data >= taken.data ? folded : taken;
    }
    if (taken.status == Status::OlderFileVersion && folded.status != Status::NewerFileVersion) {
        return folded.status == Status::OlderFileVersion && folded.data <= taken.data ? folded : taken;
    }
    return folded;
}

// Whether `convert` moves an image from or to `version`.
inline bool convertible(FileVersion version) {
    return FileVersion::minSupported <= version && version <= FileVersion::latest;
}

// The stream's manifest (header, IndexTable, entries) through the byte
// gates into `manifest`, which mirrors the stream's leading bytes, so
// identity and partition validations precede any install.
Result peekManifest(BoundedIOStream* stream, pma::Vector<char, format::ImageAllocator>& manifest);

// `visit(record)` over the identity records of a gated manifest, in table
// order, until it answers false. An identity record is a
// FragmentMetadataUnit entry at unit id 0, whatever its version, and each
// one names a partition. Type alone is not enough: no keyed lookup or
// ordinal counter resolves an entry at another id (they key on id 0), so a
// fragment admitted through one would carry no identity record, its first
// accessor would author a duplicate and its next save would stop loading.
// The records sit in the type's span, type being the table's primary sort
// key.
template<class TVisit>
inline void forEachIdentityRecord(const n2io::IndexTable& indexTable, TVisit visit) {
    const n2io::UnitType recordType = format::FragmentMetadataUnit::type();
    const n2io::Index* const tableEnd = indexTable.end();
    const n2io::Index* record = indexTable.begin();
    while (record != tableEnd && record->type != recordType) {
        ++record;
    }
    for (; record != tableEnd && record->type == recordType; ++record) {
        if (record->id == n2io::UnitId{0u} && !visit(*record)) {
            return;
        }
    }
}

// The unit's Index entry within `image`, keyed by the image's own
// (assetId, fragmentId) so units of sibling fragments in an aggregated
// image never collide. Schema-agnostic on purpose: the IndexTable sits at
// a fixed offset after ImageHeader, so view TUs avoid the full typelist's
// debug-info cost.
//
// The non-const overload routes through the const path: non-const
// `image->get(0)` binds the mutating `get`, which asserts on a ReadOnly
// backing (mutation tripwire), and the lookup itself is read-only.
template<class TUnit>
inline const n2io::Index* indexOf(const n2io::ResidentImage* image, n2io::UnitId id) {
    const auto* imageImpl = static_cast<const n2io::ImageImpl*>(image);
    const auto* indexTable = n2io::viewAs<n2io::IndexTable>(image->get(n2io::sizeOf<n2io::ImageHeader>()));
    return indexTable->get(n2io::UnitKey{TUnit::type(), TUnit::version(), id}, imageImpl->assetId(), imageImpl->fragmentId());
}

template<class TUnit>
inline n2io::Index* indexOf(n2io::ResidentImage* image, n2io::UnitId id) {
    const auto* result = indexOf<TUnit>(static_cast<const n2io::ResidentImage*>(image), id);
    return const_cast<n2io::Index*>(result);
}

namespace impl {

// The index entry of `image`'s own descriptor where it is held Ready, else
// nullptr. The descriptor's type follows the identity record's alone, so a
// scan from the front meets it past one identity record a partition: fewer
// steps than a search of the table on every image of a few partitions.
inline const n2io::Index* readyDescriptorEntryOf(const n2io::ResidentImage* image) {
    if (image == nullptr) {
        return nullptr;
    }
    const char* const base = image->get(0);
    if (base == nullptr) {
        return nullptr;
    }
    const auto* imageImpl = static_cast<const n2io::ImageImpl*>(image);
    const n2io::IndexTable* indexTable = n2io::indexTableOf(base);
    const n2io::UnitType type = format::DescriptorUnit::type();
    for (const n2io::Index* at = indexTable->begin(); at != indexTable->end() && at->type <= type; ++at) {
        if (at->type != type || at->version != format::DescriptorUnit::version() || at->id != n2io::UnitId{0u} ||
            at->assetId != imageImpl->assetId() || at->fragmentId != imageImpl->fragmentId()) {
            continue;
        }
        const auto slot = static_cast<n2io::LengthType>(at - indexTable->begin());
        const n2io::ImageImpl* const locking = n2io::impl::lockedBackingOf(image);
        if ((locking != nullptr ? locking->status(slot) : at->status()) != n2io::UnitStatus::Ready) {
            return nullptr;
        }
        return at;
    }
    return nullptr;
}

inline const format::DescriptorUnit* readyDescriptorOf(const n2io::ResidentImage* image) {
    const n2io::Index* entry = readyDescriptorEntryOf(image);
    if (entry == nullptr) {
        return nullptr;
    }
    return reinterpret_cast<const format::DescriptorUnit*>(image->get(entry->offset(image->get(0))));
}

// Whether `length` elements of type T from `at` lie inside the unit of
// `size` bytes at `head`, the first at an address T's alignment admits.
template<class T>
inline bool spanWithinUnit(const char* head, std::int64_t at, std::uint64_t length, std::uint64_t size) {
    if (at < 0 || static_cast<std::uint64_t>(at) > size) {
        return false;
    }
    return reinterpret_cast<std::uintptr_t>(head + at) % alignof(T) == 0u &&
           length <= (size - static_cast<std::uint64_t>(at)) / sizeof(T);
}

// Whether the column of T whose Array header is `field` bytes into the unit
// has its elements inside the unit, by spanWithinUnit, or holds none at an
// offset its data address is formed from safely; `*length` receives the
// header's length, never null.
template<class T>
inline bool columnWithinUnit(const char* head, std::size_t field, std::uint64_t size, n2io::LengthType* length) {
    const auto at = static_cast<std::int64_t>(field);
    n2io::RelOffType offset = 0;
    std::memcpy(&offset, head + field + offsetof(n2io::Array<T>, relOffset), sizeof(offset));
    std::memcpy(length, head + field + offsetof(n2io::Array<T>, numElements), sizeof(*length));
    if (*length == 0u) {
        // n2io's layout walk: an empty Array's relOffset is positive and reaches no further than the unit's end.
        return offset > 0 && static_cast<std::uint64_t>(offset) <= size - field;
    }
    return offset <= std::numeric_limits<std::int64_t>::max() - at && spanWithinUnit<T>(head, at + offset, *length, size);
}

// Whether the LOD columns of the descriptor readyDescriptorOf reads lie
// inside its own bytes, read by offset: what makes LODSets' typed reads
// safe over bytes no gate checked. `lodGaps` is bounded only past a non-empty
// `lodGapLengths`, the one case the statement reads it. True where no
// descriptor is Ready.
inline bool lodSetsWithinUnit(const n2io::ResidentImage* image) {
    const n2io::Index* entry = readyDescriptorEntryOf(image);
    if (entry == nullptr) {
        return true;
    }
    const std::uint64_t size = entry->size;
    if (size < sizeof(format::DescriptorUnit)) {
        return false;
    }
    const char* head = image->get(entry->offset(image->get(0)));
    n2io::LengthType gapLengths = 0u;
    n2io::LengthType length = 0u;
    if (!columnWithinUnit<LODRange>(head, offsetof(format::DescriptorUnit, lodSpans), size, &length) ||
        !columnWithinUnit<std::uint32_t>(head, offsetof(format::DescriptorUnit, lodGapOffsets), size, &length) ||
        !columnWithinUnit<std::uint32_t>(head, offsetof(format::DescriptorUnit, lodGapLengths), size, &gapLengths)) {
        return false;
    }
    return gapLengths == 0u || columnWithinUnit<LODRange>(head, offsetof(format::DescriptorUnit, lodGaps), size, &length);
}

}  // namespace impl

}  // namespace dna3
