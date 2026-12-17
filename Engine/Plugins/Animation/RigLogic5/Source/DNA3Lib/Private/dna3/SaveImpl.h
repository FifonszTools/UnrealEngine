// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Private: the save coordinator shared by Fragment::save and DNA::save, the
// payload half of the survivor rule, and the partition key the save's
// survivors share with DNA::load's twin check. Not installed.

#include "dna3/Schema.h"
#include "dna3/TypeDefs.h"
#include "dna3/Types.h"
#include "dna3/types/Aliases.h"

#include <n2io/Image.h>
#include <n2io/Macros.h>
#include <n2io/Manifest.h>
#include <n2io/Schema.h>
#include <n2io/Streaming.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <cstring>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3 {

// The backings clean rewrites in place.
inline bool cleanable(const n2io::ResidentImage* image) {
    const auto traitBits = image->traits();
    return (traitBits & n2io::traits::Mutable) != 0u && (traitBits & n2io::traits::Reloadable) == 0u;
}

// A backing's bytes as the stream a Mutable image loads from: the twin a
// Canonical save cleans in place of immutable bytes, and the fragment that
// loads another's bytes.
struct BytesStream {
    const char* bytes;
    std::size_t length;
    std::size_t position;

    std::size_t read(char* destination, std::size_t numBytes) {
        const std::size_t available = length - position;
        const std::size_t n = numBytes < available ? numBytes : available;
        std::memcpy(destination, bytes + position, n);
        position += n;
        return n;
    }

    bool seek(std::uint64_t to) {
        if (to > length) {
            return false;
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        position = static_cast<std::size_t>(to);
        N2IO_IGNORE_USELESS_CAST_POP
        return true;
    }

    std::uint64_t size() const {
        return length;
    }
};

// A streaming backing is no wire image, so its Mutable twin loads from a
// Verbatim emission of the partition collected here.
struct BytesSink {
    pma::Vector<char> bytes;

    explicit BytesSink(MemoryResource* memRes) :
        bytes{PolyAllocator<char>{memRes}} {
    }

    std::size_t write(const char* source, std::size_t numBytes) {
        bytes.insert(bytes.end(), source, source + numBytes);
        return numBytes;
    }
};

// A partition's position in an image, ordered as the table orders the two.
struct PartitionKey {
    n2io::AssetId assetId;
    n2io::FragmentId fragmentId;

    bool operator<(const PartitionKey& other) const {
        return assetId != other.assetId ? assetId < other.assetId : fragmentId < other.fragmentId;
    }

    bool operator==(const PartitionKey& other) const {
        return assetId == other.assetId && fragmentId == other.fragmentId;
    }
};

// The partitions of a table with an entry that carries flags::Dirty and is
// not Derived by the base schema's query of it, as the clean reads it: one
// walk of the table a load, every partition the load fills asked of it;
// `memRes` taken only where one is held.
class ChangedPartitions {
public:
    // Null `table`: none.
    ChangedPartitions(const n2io::IndexTable* table, MemoryResource* memRes);

    bool holds(n2io::AssetId assetId, n2io::FragmentId fragmentId) const;

private:
    pma::Vector<PartitionKey> partitions;
};

// Whether a unit of the partition (assetId, fragmentId) in `indexTable`,
// a Required one included, passes `filter`: the partition survives it, and
// its Required units are kept with what passes.
bool partitionHasSurvivor(const n2io::IndexTable& indexTable,
                          const n2io::ImageFilter& filter,
                          n2io::AssetId assetId,
                          n2io::FragmentId fragmentId,
                          const n2io::FilterContext* context);

namespace impl {

// Fragment::evict's eviction of the units of the partition `image` holds,
// under the extensions attached to the fragment it backs, with no Derived
// unit taken beside them. Returns the units evicted.
n2io::SizeType evictPartitionUnits(n2io::ResidentImage* image, const n2io::ImageFilter* filter);

}  // namespace impl

// The one clean of DNA3, of each Mutable source in place, which
// Fragment::clean and every Canonical save run: where it gives a unit that
// is not Derived another hash, every Derived unit of the source's partition
// is evicted and the source cleaned again. A save's caller runs it ahead of
// saveSourceSet and reads the contexts of the filter that save asks after
// it: the clean relocates units, the Descriptor whose LOD columns a
// filter's context reads among them; a caller refusing on that context
// refuses ahead of it.
void cleanMutableSources(av::ArrayView<n2io::ResidentImage*> sources, MemoryResource* memRes);

// The Dirty units of a Canonical save's Mutable sources, taken ahead of its
// clean, which clears the mark: a save whose write fails marks them Dirty
// again, so it leaves the changed state as it was; a unit the clean evicted
// stays evicted. `sources` outlives the object. No allocation where no
// source holds a Dirty unit, else one of the exact length: the sources are
// walked twice, the first walk counting.
class DirtyUnits {
public:
    DirtyUnits(av::ArrayView<n2io::ResidentImage*> sources, MemoryResource* memRes);
    ~DirtyUnits();

    DirtyUnits(const DirtyUnits&) = delete;
    DirtyUnits& operator=(const DirtyUnits&) = delete;

    void restore() const;

private:
    struct Marked {
        std::size_t source;
        n2io::UnitKey unit;
    };

    av::ArrayView<n2io::ResidentImage*> sources;
    PolyAllocator<Marked> alloc;
    Marked* marked;
    std::size_t numMarked;
};

// The gates of a save of one source set (a Fragment contributes one source,
// DNA several), which the caller passes ahead of any change it makes to the
// sources, a refusal changing none: the policy's, then per-partition
// residency. `*survivors` receives the partitions `filter` keeps a unit of,
// none under a null filter.
Result admitSourceSet(av::ArrayView<n2io::ResidentImage*> sources,
                      const n2io::ImageFilter* filter,
                      SavePolicy policy,
                      pma::Vector<PartitionKey>* survivors);

// The save of a source set admitSourceSet admitted, `survivors` its answer,
// as a single blob: the Mutable twins of immutable Canonical sources (the
// Mutable ones cleaned by the caller), header selection (sources[0] as
// emitted, the caller holding every source to one file version; the
// schema's expected header when empty), merged emission, byte count as the
// stream delta. Whole-backing fast paths stay with the callers.
Result saveSourceSet(av::ArrayView<n2io::ResidentImage*> sources,
                     const n2io::ImageFilter* filter,
                     SavePolicy policy,
                     const pma::Vector<PartitionKey>& survivors,
                     BoundedIOStream* stream,
                     MemoryResource* memRes);

}  // namespace dna3
