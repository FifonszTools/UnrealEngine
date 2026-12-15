// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/ValidationImpl.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"

#include <arrayview/ArrayView.h>

#include <n2io/Image.h>
#include <n2io/Macros.h>
#include <n2io/Manifest.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>
#include <n2io/Types.h>
#include <n2io/Utils.h>
#include <n2io/Validation.h>

#include <cassert>
#include <cstddef>
#include <cstdint>

namespace dna3 {
namespace impl {

namespace {

// The layout declared for a (type, version), and whether any layout names
// the type at all - so a miss can tell a foreign unit from one the schema
// declares at another version.
struct LayoutLookup {
    const KeyColumnLayout* exact;
    bool typeDeclared;
};

// The first layout not ordered before (type, version) is the exact one
// where it matches; the type's other versions sit beside it.
LayoutLookup layoutOf(const KeyColumnLayout* layouts, std::size_t numLayouts, n2io::UnitType type, n2io::VersionType version) {
    std::size_t low = 0u;
    std::size_t high = numLayouts;
    while (low < high) {
        const std::size_t middle = low + (high - low) / 2u;
        if (precedes(layouts[middle], type, version)) {
            low = middle + 1u;
        } else {
            high = middle;
        }
    }
    const bool atType = low < numLayouts && layouts[low].type == type;
    const bool pastType = low > 0u && layouts[low - 1u].type == type;
    return LayoutLookup{atType && layouts[low].version == version ? &layouts[low] : nullptr, atType || pastType};
}

// The SlotMap ids of a keyed unit, bounded as the UnitLayout gate bounds a
// payload - the key inside the unit, the ids header inside the key, the
// data past the aligned struct prefix so the ids never alias the unit's
// own fixed words - every bound by comparison (the scan runs on bytes the
// UnitLayout gate has not validated, so a stored offset is bounded before
// it is used, and the layout's constants are bounded like the bytes). Empty
// when a span escapes or lands misaligned - a readable empty column is no
// refusal, so the caller tests the view's data, not its size.
av::ArrayView<const n2io::PersistentId> keyIdsOf(const char* unitBytes, n2io::SizeType unitSize, const KeyColumnLayout& layout) {
    using Ids = n2io::Array<n2io::PersistentId>;
    const av::ArrayView<const n2io::PersistentId> unreadable{};
    if (unitBytes == nullptr || layout.keyAlign == 0u || (layout.keyAlign & (layout.keyAlign - 1u)) != 0u) {
        return unreadable;
    }
    if (unitSize < layout.keyOffset || unitSize - layout.keyOffset < layout.keySize ||
        reinterpret_cast<std::uintptr_t>(unitBytes + layout.keyOffset) % layout.keyAlign != 0u) {
        return unreadable;
    }
    if (layout.idsOffset < layout.keyOffset || layout.keySize < sizeof(Ids) ||
        layout.idsOffset - layout.keyOffset > layout.keySize - sizeof(Ids) ||
        reinterpret_cast<std::uintptr_t>(unitBytes + layout.idsOffset) % alignof(Ids) != 0u) {
        return unreadable;
    }
    if (layout.payloadStart < layout.idsOffset + sizeof(Ids) || layout.payloadStart < layout.keyOffset + layout.keySize ||
        layout.payloadStart > unitSize) {
        return unreadable;
    }
    const Ids* ids = reinterpret_cast<const Ids*>(unitBytes + layout.idsOffset);
    const auto relOffset = ids->offset();
    if (relOffset < 0 || static_cast<n2io::SizeType>(relOffset) > unitSize - layout.idsOffset) {
        return unreadable;
    }
    const n2io::SizeType dataOffset = layout.idsOffset + static_cast<n2io::SizeType>(relOffset);
    const n2io::LengthType length = ids->length();
    if (dataOffset < layout.payloadStart || length > (unitSize - dataOffset) / sizeof(n2io::PersistentId) ||
        reinterpret_cast<std::uintptr_t>(unitBytes + dataOffset) % alignof(n2io::PersistentId) != 0u) {
        return unreadable;
    }
    N2IO_IGNORE_USELESS_CAST_PUSH
    return av::ArrayView<const n2io::PersistentId>{reinterpret_cast<const n2io::PersistentId*>(unitBytes + dataOffset),
                                                   static_cast<std::size_t>(length)};
    N2IO_IGNORE_USELESS_CAST_POP
}

// The next-ordinal cells within a metadata unit's bytes, bounded the same
// way; null when the unit cannot carry them.
const n2io::Array<std::uint32_t>* ordinalCellsOf(const char* unitBytes, n2io::SizeType unitSize) {
    using Cells = n2io::Array<std::uint32_t>;
    const n2io::SizeType headerOffset = offsetof(format::FragmentMetadataUnit, nextOrdinalByObjectType);
    const n2io::SizeType payloadStart =
        n2io::aligned<n2io::SizeType>(sizeof(format::FragmentMetadataUnit), N2IO_DEFAULT_ALIGNMENT);
    if (unitBytes == nullptr || unitSize < headerOffset + sizeof(Cells) ||
        reinterpret_cast<std::uintptr_t>(unitBytes + headerOffset) % alignof(Cells) != 0u) {
        return nullptr;
    }
    const Cells* cells = reinterpret_cast<const Cells*>(unitBytes + headerOffset);
    const auto relOffset = cells->offset();
    if (relOffset < 0 || static_cast<n2io::SizeType>(relOffset) > unitSize - headerOffset) {
        return nullptr;
    }
    const n2io::SizeType dataOffset = headerOffset + static_cast<n2io::SizeType>(relOffset);
    if (dataOffset < payloadStart || cells->length() > (unitSize - dataOffset) / sizeof(std::uint32_t) ||
        reinterpret_cast<std::uintptr_t>(unitBytes + dataOffset) % alignof(std::uint32_t) != 0u) {
        return nullptr;
    }
    return cells;
}

// Whether the unit of `idx`, an entry of `indexTable`, is resident: the
// validator's own read, parallel to the machinery's and sharing nothing
// with it - the entry's slot counted from the table's first, the status
// the image answers for it.
bool isResident(const n2io::ResidentImage* image, const n2io::IndexTable* indexTable, const n2io::Index& idx) {
    const auto slot = static_cast<n2io::LengthType>(&idx - indexTable->indices.data());
    return image->status(slot) == n2io::UnitStatus::Ready;
}

// The partition's ordinal source, located version-exact through its
// identity record: Ok with `cells` over its next-ordinal cells, the
// refusing Status otherwise.
Status ordinalCountersOf(const n2io::ResidentImage* image,
                         n2io::AssetId assetId,
                         n2io::FragmentId fragmentId,
                         av::ArrayView<const std::uint32_t>& cells) {
    const n2io::IndexTable* indexTable = n2io::indexTableOf(static_cast<const n2io::Image*>(image));
    if (indexTable == nullptr) {
        return Status::CorruptManifest;
    }
    const n2io::Index* metadataIdx = indexTable->get(
        n2io::UnitKey{format::FragmentMetadataUnit::type(), format::FragmentMetadataUnit::version(), n2io::UnitId{0u}},
        assetId,
        fragmentId);
    if (metadataIdx == nullptr) {
        return Status::UnknownUnit;
    }
    if (!isResident(image, indexTable, *metadataIdx)) {
        return Status::UnitNotResident;
    }
    const char* base = image->get(0);
    if (base == nullptr) {
        return Status::CorruptManifest;
    }
    const n2io::Array<std::uint32_t>* array = ordinalCellsOf(image->get(metadataIdx->offset(base)), metadataIdx->size);
    if (array == nullptr) {
        return Status::CorruptUnit;
    }
    N2IO_IGNORE_USELESS_CAST_PUSH
    cells = av::ArrayView<const std::uint32_t>{array->data(), static_cast<std::size_t>(array->length())};
    N2IO_IGNORE_USELESS_CAST_POP
    return Status::Ok;
}

struct StoredOrdinalGate {
    av::ArrayView<const std::uint32_t> cells;
    n2io::DatabaseId databaseId;
    n2io::AssetId assetId;
    n2io::FragmentId fragmentId;

    Status operator()(av::ArrayView<const n2io::PersistentId> ids) const {
        for (std::size_t i = 0; i < ids.size(); ++i) {
            const n2io::PersistentId& id = ids[i];
            if (id == n2io::PersistentId{} || id.databaseId() != databaseId || id.assetId() != assetId ||
                id.fragmentId() != fragmentId) {
                continue;
            }
            const auto kind = id.objectType();
            if (kind.value >= cells.size() || id.ordinal() >= cells[kind.value]) {
                return Status::OrdinalCounterBehind;
            }
        }
        return Status::Ok;
    }
};

struct IdentityCarrierGate {
    n2io::DatabaseId databaseId;
    n2io::AssetId assetId;
    n2io::FragmentId fragmentId;

    Status operator()(av::ArrayView<const n2io::PersistentId> ids) const {
        for (std::size_t i = 0; i < ids.size(); ++i) {
            const n2io::PersistentId& id = ids[i];
            if (id != n2io::PersistentId{} && id.databaseId() == databaseId && id.assetId() == assetId &&
                id.fragmentId() == fragmentId) {
                return Status::RemapFailed;
            }
        }
        return Status::Ok;
    }
};

// Every unit `scope` admits through its layout: a unit no layout names at
// its version is UnknownUnit when the type is declared at another version,
// not validated otherwise; a keyed unit's key column must be Ready and
// readable, then goes to the gate.
template<class TGate>
Status validateKeyColumns(const n2io::ResidentImage* image,
                          n2io::validation::EntryScope scope,
                          const KeyColumnLayout* layouts,
                          std::size_t numLayouts,
                          const TGate& gate) {
    assert(isSorted(layouts, numLayouts) && "a key-column layout table out of (type, version) order");
    const n2io::IndexTable* indexTable = n2io::indexTableOf(static_cast<const n2io::Image*>(image));
    if (indexTable == nullptr) {
        return Status::CorruptManifest;
    }
    const char* base = image->get(0);
    if (base == nullptr) {
        return Status::CorruptManifest;
    }
    n2io::impl::IndexQuery query{indexTable};
    for (const n2io::Index& idx : *indexTable) {
        if (!scope.admits(query.of<format::DNASchema>(idx))) {
            continue;
        }
        const LayoutLookup lookup = layoutOf(layouts, numLayouts, idx.type, idx.version);
        if (lookup.exact == nullptr) {
            if (lookup.typeDeclared) {
                return Status::UnknownUnit;
            }
            continue;
        }
        if (!lookup.exact->keyed) {
            continue;
        }
        if (!isResident(image, indexTable, idx)) {
            return Status::UnitNotResident;
        }
        const av::ArrayView<const n2io::PersistentId> ids = keyIdsOf(image->get(idx.offset(base)), idx.size, *lookup.exact);
        if (ids.data() == nullptr) {
            return Status::CorruptUnit;
        }
        const Status status = gate(ids);
        if (status != Status::Ok) {
            return status;
        }
    }
    return Status::Ok;
}

}  // namespace

bool holdsReadyUnits(const n2io::ResidentImage* image, n2io::validation::EntryScope scope) {
    // An image holding no manifest has no unit to wait for; a backing that is
    // not Reloadable holds each as it stands.
    if (!n2io::validation::hasValidIndexLength(image) || (image->traitsCached() & n2io::traits::Reloadable) == 0u) {
        return true;
    }
    const n2io::IndexTable& indexTable = *n2io::indexTableOf(static_cast<const n2io::Image*>(image));
    const n2io::validation::EntrySpan span = n2io::validation::spanOf(indexTable, scope);
    n2io::impl::IndexQuery query{&indexTable};
    for (n2io::LengthType i = span.first; i < span.end; ++i) {
        if (scope.admits(query.of<format::DNASchema>(indexTable.indices[i])) && image->status(i) != n2io::UnitStatus::Ready) {
            return false;
        }
    }
    return true;
}

Status validateOrdinalCounters(const n2io::ResidentImage* image,
                               n2io::AssetId assetId,
                               n2io::FragmentId fragmentId,
                               const n2io::ImageFilter* filter,
                               const KeyColumnLayout* layouts,
                               std::size_t numLayouts) {
    av::ArrayView<const std::uint32_t> cells;
    const Status source = ordinalCountersOf(image, assetId, fragmentId, cells);
    if (source != Status::Ok) {
        return source;
    }
    const StoredOrdinalGate gate{cells, image->databaseId(), assetId, fragmentId};
    return validateKeyColumns(image, n2io::validation::partitionOf(assetId, fragmentId, filter), layouts, numLayouts, gate);
}

Status validateIdentityCarry(const n2io::ResidentImage* image,
                             n2io::AssetId assetId,
                             n2io::FragmentId fragmentId,
                             n2io::DatabaseId targetDatabaseId,
                             n2io::AssetId targetAssetId,
                             n2io::FragmentId targetFragmentId,
                             const KeyColumnLayout* layouts,
                             std::size_t numLayouts) {
    const IdentityCarrierGate gate{targetDatabaseId, targetAssetId, targetFragmentId};
    return validateKeyColumns(image, n2io::validation::partitionOf(assetId, fragmentId), layouts, numLayouts, gate);
}

}  // namespace impl
}  // namespace dna3
