// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <dna3tools/FormatExtension.h>

#include "dna3tools/FormatGate.h"
#include "dna3tools/FormatSchema.h"

#include <dna3/Backing.h>
#include <dna3/DNA.h>
#include <dna3/ExtensionImpl.h>
#include <dna3/Introspect.h>
#include <dna3/IntrospectImpl.h>
#include <dna3/Types.h>
#include <dna3/types/Aliases.h>
#include <dna3algo/Objects.h>
#include <dna3algo/Types.h>

#include <n2io/Image.h>
#include <n2io/Macros.h>
#include <n2io/Manifest.h>
#include <n2io/Types.h>
#include <n2io/Utils.h>
#include <n2io/Validation.h>

#include <arrayview/ArrayView.h>

#include <pma/MemoryResource.h>
#include <pma/PolyAllocator.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstdio>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

FormatExtension::~FormatExtension() = default;

namespace {

class FormatExtensionImpl final
    : public dna3::ext::FragmentExtensionImpl<FormatSchema, FormatExtension, dna3::format::DNASchema> {
public:
    using FragmentExtensionImpl::FragmentExtensionImpl;
};

// Whether every Required column is as long as its anchor: the UnitLayout
// gate admits an empty one beside a populated anchor, and the recorders
// index a Required column by the anchor's entry.
bool columnLengthsAgree(const format::FormatSourceUnit& unit) {
    const auto length = unit.formatTags.length();
    return unit.fileGenerations.length() == length && unit.fileVersions.length() == length &&
           unit.databaseMaxLODs.length() == length && unit.databaseComplexities.length() == length;
}

// `slotNames`, absent or parallel to the entries by the UnitLayout tier,
// holds per entry a row empty or a name per slot of its order.
bool columnLengthsAgree(const format::FormatOrderUnit& unit) {
    const auto length = unit.formatTags.length();
    if (unit.objectTypes.length() != length || unit.orders.length() != length) {
        return false;
    }
    if (unit.slotNames.length() == 0u) {
        return true;
    }
    for (n2io::LengthType i = 0; i < length; ++i) {
        const auto names = unit.slotNames.data()[i].length();
        if (names != 0u && names != unit.orders.data()[i].length()) {
            return false;
        }
    }
    return true;
}

bool columnLengthsAgree(const format::FormatNameUnit& unit) {
    const auto length = unit.objectIds.length();
    return unit.formatTags.length() == length && unit.names.length() == length;
}

bool columnLengthsAgree(const format::FormatLODSetUnit& unit) {
    const auto length = unit.objectIds.length();
    return unit.formatTags.length() == length && unit.lodSets.length() == length;
}

bool columnLengthsAgree(const format::RDFMeshUnit& unit) {
    return unit.numBlendShapeChannels.length() == unit.meshIds.length();
}

// The unit start is asked where a conversion unit dispatches: an entry of
// another type may be a streaming backing's cold slot, which has none.
struct UnitColumnLengths {
    const n2io::ResidentImage* image;
    const n2io::Index* index;
    bool agree;

    template<class TUnit>
    void operator()() {
        agree = columnLengthsAgree(*n2io::viewAs<TUnit>(image->get(index->offset(image->get(0)))));
    }
};

// Whether an index entry `scope` admits is a conversion unit.
bool holdsFormatUnit(const n2io::IndexTable* table, n2io::validation::EntryScope scope) {
    n2io::impl::IndexQuery query{table};
    for (n2io::LengthType i = 0; i < table->indices.length(); ++i) {
        const n2io::Index& index = table->indices[i];
        n2io::UnitDispatchDetector detector;
        if (scope.admits(query.of<FormatUnitsSchema>(index)) && FormatUnitsSchema::forUnit(index.type, index.version, detector)) {
            return true;
        }
    }
    return false;
}

// Whether every conversion unit among the index entries `scope` admits
// holds its Required columns at its anchor's length, read from `image`
// after the UnitLayout tier bounded those units.
bool columnLengthsAgree(const n2io::IndexTable* table, const n2io::ResidentImage* image, n2io::validation::EntryScope scope) {
    n2io::impl::IndexQuery query{table};
    for (n2io::LengthType i = 0; i < table->indices.length(); ++i) {
        const n2io::Index& index = table->indices[i];
        if (!scope.admits(query.of<FormatUnitsSchema>(index))) {
            continue;
        }
        UnitColumnLengths dispatch{image, &index, true};
        FormatUnitsSchema::forUnit(index.type, index.version, dispatch);
        if (!dispatch.agree) {
            return false;
        }
    }
    return true;
}

class AnyLODRange final : public dna3algo::LODRangeEnumerator {
public:
    bool visit(const dna3::LODRange& /*range*/) override {
        return false;
    }
};

}  // namespace

FormatExtension* FormatExtension::create(dna3::Fragment* base, pma::MemoryResource* memRes) {
    return dna3::PolyAllocator<FormatExtensionImpl>{memRes}.newObject(base, memRes);
}

void FormatExtension::destroy(const FormatExtension* instance) {
    if (instance == nullptr) {
        return;
    }
    auto* impl = const_cast<FormatExtensionImpl*>(static_cast<const FormatExtensionImpl*>(instance));
    dna3::PolyAllocator<FormatExtensionImpl> alloc{impl->memRes()};
    alloc.deleteObject(impl);
}

bool FormatExtension::attached(const dna3::Fragment& fragment) {
    dna3::UnitDeclarations declarations{format::FormatSourceUnit::type(),
                                        format::FormatSourceUnit::version(),
                                        dna3::FileVersion::latest};
    // A refused walk leaves the records handed ahead of the refusal.
    static_cast<void>(dna3::impl::introspect(fragment, declarations, dna3::impl::Pass::Delta));
    return declarations.declared;
}

bool formatUnitsGated(const dna3::Fragment& fragment) {
    const n2io::ResidentImage* image = dna3::ext::image(&fragment);
    if (!n2io::validation::hasValidIndexLength(image)) {
        return false;
    }
    const n2io::IndexTable* table = n2io::indexTableOf(image);
    const auto scope = n2io::validation::partitionOf(fragment.assetId(), fragment.fragmentId());
    if (!holdsFormatUnit(table, scope)) {
        return true;
    }
    return dna3::ext::validate<FormatDeltaSchema>(fragment, dna3::ValidationTier::Structural) &&
           columnLengthsAgree(table, image, scope);
}

bool conversionGated(const dna3::Fragment& fragment, const char* caller, const char* verb) {
    // A Partitioned unit's activity: lodsOf answers it, or refuses every one.
    AnyLODRange any;
    const dna3algo::Result activity =
        dna3algo::lodsOf(fragment, n2io::UnitKey{dna3::units::jointIdTable, n2io::VersionType{0u}, n2io::UnitId{0u}}, &any);
    if (activity.status != dna3algo::Status::Ok && activity.status != dna3algo::Status::Cancelled) {
        std::fprintf(stderr,
                     "%s: dna3algo::lodsOf answers %s for the fragment's LODs; the %s refuses\n",
                     caller,
                     dna3algo::statusName(activity.status),
                     verb);
        return false;
    }
    if (!formatUnitsGated(fragment)) {
        std::fprintf(stderr, "%s: the conversion units fail their gate; the %s refuses\n", caller, verb);
        return false;
    }
    return true;
}

bool formatUnitsGated(av::ConstArrayView<char> image, pma::MemoryResource* memRes) {
    if (!n2io::validation::isValidHeader<dna3::format::DNASchema>(image.data(), image.size()) ||
        !n2io::validation::isValidIndexTable(image.data(), image.size(), image.size())) {
        return true;
    }
    const n2io::IndexTable* table = n2io::indexTableOf(image.data());
    if (!holdsFormatUnit(table, n2io::validation::wholeImage())) {
        return true;
    }
    // A load answering NewerFileVersion attaches its fragments too.
    const auto database = dna3::makeScoped<dna3::DNA>(memRes);
    static_cast<void>(database->load(image.data(), image.size()));
    const dna3::DNA& loaded = *database;
    for (const dna3::Fragment* fragment : loaded.fragments()) {
        if (!formatUnitsGated(*fragment)) {
            return false;
        }
    }
    for (n2io::LengthType i = 0; i < table->indices.length(); ++i) {
        const n2io::Index& index = table->indices[i];
        n2io::UnitDispatchDetector detector;
        if (FormatUnitsSchema::forUnit(index.type, index.version, detector) &&
            loaded.find(index.assetId, index.fragmentId) == nullptr) {
            return false;
        }
    }
    return true;
}

}  // namespace dna3tools
