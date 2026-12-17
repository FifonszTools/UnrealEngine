// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/compiledunits/CompiledMetadataCheck.h"

#include "riglogic5/compiledunits/CompiledMetadataReader.h"
#include "riglogic5/compiledunits/CompiledTables.h"
#include "riglogic5/compiledunits/CompiledUnitWriter.h"
#include "riglogic5/compiledunits/CompiledUnitsSchema.h"
#include "riglogic5/riglogic/Slots.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/system/simd/Detect.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/utils/Macros.h"

#include <dna3/ExtensionImpl.h>
#include <dna3/Fragment.h>
#include <dna3/SchemaTypeList.h>

#include <n2io/Flags.h>
#include <n2io/Insert.h>
#include <n2io/Manifest.h>

#include <algorithm>
#include <limits>
#include <type_traits>

namespace rl5 {

namespace impl {

namespace {

struct TypedCompiledUnit {
    UnitType type;
    bool typed;

    template<class TUnit>
    void operator()() {
        typed = typed || ((TUnit::type() == type) && CompiledArraysOf<TUnit>::kTyped);
    }
};

}  // namespace

static_assert(std::is_same<SourceTypes, CompiledUnitsClosures::Types>::value, "SourceTypes is the closures' Types");
static_assert(std::is_same<CompiledUnitsGraph::Bits, CompiledUnitsClosures::Bits>::value,
              "a module's closure is the closures' Bits");

SourceTypes compiledSourceTypes(UnitType compiled) {
    return compiledSourceTypesOf<format::CompiledUnitsSchema>(compiled);
}

bool compiledKeyedTable(UnitType type) {
    return CompiledUnitsClosures::keyedTable(type);
}

bool compiledTypedValues(UnitType type) {
    TypedCompiledUnit compiled{type, false};
    CompiledUnitsDelta::forEachUnit(compiled);
    return compiled.typed;
}

CompiledSources::CompiledSources() :
    formed{false} {
}

bool CompiledSources::madeFrom(const Module& sourceModule, UnitType type) const {
    const std::size_t rank = CompiledUnitsClosures::rankOf(type);
    return (rank != CompiledUnitsClosures::kNumTypes) && sourceModule.closure.holds(rank);
}

namespace {

// The closures of a module's two compiled unit types joined; the Singleton unit's nothing where it names none.
CompiledSources::Module sourceModuleOf(const ModuleMetadata& stated) {
    using Closures = CompiledUnitsClosures;
    const Closures::Closure closure = Closures::closureOf(stated.compiledUnitType);
    if (stated.compiledSingletonUnitType == UnitType{}) {
        return CompiledSources::Module{stated.compiledUnitType, UnitType{}, closure.numSourceTypes, closure.sources};
    }
    const Closures::Bits sources =
        joined(closure.sources, Closures::closureOf(stated.compiledSingletonUnitType).sources, WordIndices<Closures::kWords>{});
    std::uint32_t numSourceTypes = 0u;
    for (std::size_t rank = 0u; rank < Closures::kNumTypes; ++rank) {
        numSourceTypes += sources.holds(rank) ? 1u : 0u;
    }
    return CompiledSources::Module{stated.compiledUnitType, stated.compiledSingletonUnitType, numSourceTypes, sources};
}

}  // namespace

CompiledSources compiledSources(ConstArrayView<ModuleInstance> modules) {
    using Closures = CompiledUnitsClosures;
    CompiledSources sources;
    Closures::Bits sourceTypes{};
    for (const ModuleInstance& registered : modules) {
        const ModuleMetadata stated = registered.computeModule->metadata();
        const UnitType compiled = stated.compiledUnitType;
        const auto entered = [compiled](const CompiledSources::Module& m) { return m.compiledUnitType == compiled; };
        if (!n2io::impl::UnitTypeIn<CompiledUnitsDelta::Units>::holds(compiled) ||
            std::any_of(sources.modules.begin(), sources.modules.end(), entered)) {
            continue;
        }
        const CompiledSources::Module sourceModule = sourceModuleOf(stated);
        sources.modules.push_back(sourceModule);
        sourceTypes = joined(sourceTypes, sourceModule.closure, WordIndices<Closures::kWords>{});
    }
    for (std::size_t rank = 0u; rank < Closures::kNumTypes; ++rank) {
        if (sourceTypes.holds(rank)) {
            sources.types.push_back(Closures::kRising[rank]);
        }
    }
    sources.formed = true;
    return sources;
}

const ModuleInstance* compiledModuleOf(ConstArrayView<ModuleInstance> modules, UnitType compiledUnitType) {
    for (const ModuleInstance& instance : modules) {
        const ModuleMetadata stated = instance.computeModule->metadata();
        if ((compiledUnitType != UnitType{}) &&
            ((stated.compiledUnitType == compiledUnitType) || (stated.compiledSingletonUnitType == compiledUnitType))) {
            return &instance;
        }
    }
    return nullptr;
}

namespace {

bool sourceType(ConstArrayView<UnitType> sourceTypes, UnitType type) {
    return std::binary_search(sourceTypes.begin(), sourceTypes.end(), type);
}

bool keyBefore(const format::CompiledSource& a, const format::CompiledSource& b) {
    if (a.type != b.type) {
        return a.type < b.type;
    }
    if (a.version != b.version) {
        return a.version < b.version;
    }
    return a.id < b.id;
}

CompiledUnitResidence residenceOf(const n2io::Index* entry) {
    if (entry == nullptr) {
        return CompiledUnitResidence::Unlisted;
    }
    return (entry->status() == n2io::UnitStatus::Ready) ? CompiledUnitResidence::Ready : CompiledUnitResidence::NotReady;
}

bool unitlessBefore(const format::CompiledUnitlessId& a, const format::CompiledUnitlessId& b) {
    return (a.compiledUnitType != b.compiledUnitType) ? (a.compiledUnitType < b.compiledUnitType) : (a.id < b.id);
}

// Whether `visit` returns true for an index entry of `type` of `fragment`, asked of each in key order up to the first that
// does: one pass over the type's entries with no lookup an entry, so a type listed at many forged versions, or by many
// other fragments, costs its entries once. Forced inline, as ownListingOf (measured: out of line, the Restore check of
// Synthetic took 5.8 percent more instructions).
template<class TVisit>
FORCE_INLINE bool anyOwnEntry(const Fragment& fragment, UnitType type, TVisit visit) {
    const n2io::IndexTable* table = n2io::indexTableOf(dna3::ext::image(&fragment));
    const n2io::LengthType length = table->indices.length();
    const n2io::AssetId assetId = fragment.assetId();
    const n2io::FragmentId fragmentId = fragment.fragmentId();
    n2io::Index first{};
    first.type = type;
    for (n2io::LengthType i = table->lowerBound(first, length); (i < length) && (table->indices[i].type == type); ++i) {
        const n2io::Index& entry = table->indices[i];
        if ((entry.assetId == assetId) && (entry.fragmentId == fragmentId) && visit(entry)) {
            return true;
        }
    }
    return false;
}

// The units the manifest lists of `type` of `fragment`, whatever another fragment lists of it: `numVersions` 0 where it
// lists none, 1 where all stand at one unit version (`version`), 2 where they do not, a version twin no dump writes (each
// writes its compiled units at version 0); `numBelow`, those at an id below `ids.numIds()`, at any version; `numEvaluated`,
// those at an id `ids` evaluates, at any version.
struct OwnListing {
    std::uint32_t numVersions;
    n2io::VersionType version;
    std::uint32_t numBelow;
    std::uint32_t numEvaluated;
};

// `ids` answers numIds() and evaluates(id), as EvaluatedIds does.
template<class TIds>
FORCE_INLINE OwnListing ownListingOf(const Fragment& fragment, UnitType type, const TIds& ids) {
    OwnListing listed{0u, n2io::VersionType{}, 0u, 0u};
    anyOwnEntry(fragment, type, [&listed, &ids](const n2io::Index& entry) {
        if (listed.numVersions == 0u) {
            listed = OwnListing{1u, entry.version, 0u, 0u};
        }
        listed.numVersions = (entry.version == listed.version) ? listed.numVersions : 2u;
        listed.numBelow += (entry.id < ids.numIds()) ? 1u : 0u;
        listed.numEvaluated += ids.evaluates(entry.id) ? 1u : 0u;
        return false;
    });
    return listed;
}

// No id: ownListingOf then reads the unit versions alone.
struct NoIds {
    std::uint32_t numIds() const {
        return 0u;
    }

    bool evaluates(n2io::UnitId) const {
        return false;
    }
};

// A unitless id naming no listed module, past `fragment`'s unit id span, not behind the one before it in key order, or
// at which the manifest lists a unit of its type of the fragment (Ready or not), is Damaged, and so is one of a type the
// manifest lists of the fragment at two unit versions: each id is looked up by its exact key.
Result checkUnitlessIds(const Fragment& fragment, const CompiledMetadataView& view) {
    const ConstArrayView<format::CompiledModule> listed = view.modules;
    const n2io::IndexTable* table = n2io::indexTableOf(dna3::ext::image(&fragment));
    const ConstArrayView<format::CompiledUnitlessId> unitless = view.unitlessIds;
    const n2io::UnitId span = (unitless.size() == 0u) ? 0u : fragment.unitIdSpan();
    OwnListing versions{0u, n2io::VersionType{}, 0u, 0u};
    for (std::size_t i = 0u; i < unitless.size(); ++i) {
        const format::CompiledUnitlessId& at = unitless[i];
        const bool named = std::any_of(listed.begin(), listed.end(), [&at](const format::CompiledModule& listedModule) {
            return listedModule.compiledUnitType == at.compiledUnitType;
        });
        if (!named || (at.id >= span) || ((i != 0u) && !unitlessBefore(unitless[i - 1u], at))) {
            return compiledUnitRefused(CompilationStatus::Damaged);
        }
        if ((i == 0u) || (unitless[i - 1u].compiledUnitType != at.compiledUnitType)) {
            versions = ownListingOf(fragment, at.compiledUnitType, NoIds{});
        }
        const bool held = (versions.numVersions == 1u) && (table->get(n2io::UnitKey{at.compiledUnitType, versions.version, at.id},
                                                                      fragment.assetId(),
                                                                      fragment.fragmentId()) != nullptr);
        if ((versions.numVersions > 1u) || held) {
            return compiledUnitRefused(CompilationStatus::Damaged);
        }
    }
    return Status::Ok;
}

// A slot table past `fragment`'s unit id span, of no address space, or not behind the one before it in key order is
// Damaged; a length of zero is a table of no object. Each length is the rig's to hold against the id table it reads.
Result checkSlotTables(const Fragment& fragment, const CompiledMetadataView& view) {
    const ConstArrayView<format::CompiledSlotTable> tables = view.slotTables;
    const n2io::UnitId span = (tables.size() == 0u) ? 0u : fragment.unitIdSpan();
    for (std::size_t i = 0u; i < tables.size(); ++i) {
        const format::CompiledSlotTable& table = tables[i];
        if ((table.unitId >= span) || (spaceIndex(table.space) >= kNumAddressSpaces) ||
            ((i != 0u) && !slotTableBefore(tables[i - 1u], table))) {
            return compiledUnitRefused(CompilationStatus::Damaged);
        }
    }
    return Status::Ok;
}

// Whether the manifest lists a unit of `compiledUnitType` of `fragment` at an id below `numIds`. A unit a version twin of
// another counts, though the restore's lookup by id reads it as none: no dump writes twins, and a type whose every unit
// is one is then held as one listing a unit.
bool listsCompiledUnit(const Fragment& fragment, UnitType compiledUnitType, std::uint32_t numIds) {
    return anyOwnEntry(fragment, compiledUnitType, [numIds](const n2io::Index& entry) { return entry.id < numIds; });
}

// Whether the manifest lists a unit of `fragment` of a module stating `stated`: of its compiled unit type at an id below
// `numIds`, or its Singleton unit, at id 0.
bool listsModuleUnit(const Fragment& fragment, const ModuleMetadata& stated, std::uint32_t numIds) {
    return listsCompiledUnit(fragment, stated.compiledUnitType, numIds) ||
           ((stated.compiledSingletonUnitType != UnitType{}) &&
            listsCompiledUnit(fragment, stated.compiledSingletonUnitType, 1u));
}

// More modules than the schema declares compiled unit types, or one listed twice, is Damaged ahead of any other finding,
// bounding the walks over them. A listed module `modules` does not register is passed over; one it registers whose
// compiled unit `fragment`'s manifest lists at an id a restore reads (listsCompiledUnit) is held to its compiled format
// (Build): a module listed with no unit has none read, so it stops no restore of another's. A block layout not the rig's
// is no finding here: the module's `validate` decides whether its units alone restore.
Result checkModules(const Fragment& fragment,
                    ConstArrayView<format::CompiledModule> listed,
                    ConstArrayView<ModuleInstance> modules) {
    if (listed.size() > CompiledUnitTypes::kNumTypes) {
        return compiledUnitRefused(CompilationStatus::Damaged);
    }
    for (std::size_t i = 0u; i < listed.size(); ++i) {
        for (std::size_t j = 0u; j < i; ++j) {
            if (listed[j].compiledUnitType == listed[i].compiledUnitType) {
                return compiledUnitRefused(CompilationStatus::Damaged);
            }
        }
    }
    // A unit of the fragment sits below its unit id span, so the chunks bound the ids a restore reads alone.
    const auto numIds = static_cast<std::uint32_t>(
        std::min<std::size_t>(lodSetsOf(fragment).numChunks(), std::numeric_limits<std::uint32_t>::max()));
    for (const format::CompiledModule& entry : listed) {
        const ModuleInstance* registered = compiledModuleOf(modules, entry.compiledUnitType);
        const ModuleMetadata metadata = (registered != nullptr) ? registered->computeModule->metadata()
                                                                : ModuleMetadata{{}, UnitType{}, 0u, 0u, {}, UnitType{}};
        if ((registered == nullptr) || (metadata.compiledUnitType != entry.compiledUnitType) ||
            !listsModuleUnit(fragment, metadata, numIds)) {
            continue;
        }
        if (metadata.compiledFormat != entry.compiledFormat) {
            return compiledUnitRefused(CompilationStatus::Build);
        }
    }
    return Status::Ok;
}

// The storage type is no finding here: a module's `validate` refuses it where its units hold typed values.
Result checkConfiguration(const format::CompiledMetadataUnit& unit, const Configuration& config) {
    const bool same = (unit.rotationType == config.rotationType) && (unit.guiMapping == config.guiMapping);
    return same ? Result{Status::Ok} : compiledUnitRefused(CompilationStatus::Configuration);
}

// A listed module `modules` registers whose compiled unit type's schema closure is empty, or holds no place in it, is
// Source: no edit would stale its unit.
Result checkSources(const Fragment& fragment,
                    const CompiledMetadataView& view,
                    ConstArrayView<ModuleInstance> modules,
                    const CompiledSources& closures) {
    for (const format::CompiledModule& listed : view.modules) {
        if (compiledModuleOf(modules, listed.compiledUnitType) == nullptr) {
            continue;
        }
        const auto sourceModule =
            std::find_if(closures.modules.begin(), closures.modules.end(), [&listed](const CompiledSources::Module& candidate) {
                return candidate.compiledUnitType == listed.compiledUnitType;
            });
        if ((sourceModule == closures.modules.end()) || (sourceModule->numSourceTypes == 0u)) {
            return compiledUnitRefused(CompilationStatus::Source);
        }
    }
    const ConstArrayView<format::CompiledSource> sources = view.sources;
    const ConstArrayView<UnitType> sourceTypes = closures.types.view();
    const n2io::IndexTable* table = n2io::indexTableOf(dna3::ext::image(&fragment));
    std::size_t recorded = 0u;
    for (std::size_t i = 0u; i < sources.size(); ++i) {
        const format::CompiledSource& source = sources[i];
        if ((i != 0u) && !keyBefore(sources[i - 1u], source)) {
            return compiledUnitRefused(CompilationStatus::Source);
        }
        if (!sourceType(sourceTypes, source.type)) {
            continue;
        }
        ++recorded;
        const n2io::Index* entry =
            table->get(n2io::UnitKey{source.type, source.version, source.id}, fragment.assetId(), fragment.fragmentId());
        if ((entry == nullptr) || ((entry->flags & n2io::flags::Dirty) != 0u) || (entry->hash != source.hash)) {
            return compiledUnitRefused(CompilationStatus::Source);
        }
    }
    std::size_t held = 0u;
    for (n2io::LengthType i = 0u; i < table->indices.length(); ++i) {
        const n2io::Index& entry = table->indices[i];
        if ((entry.assetId == fragment.assetId()) && (entry.fragmentId == fragment.fragmentId()) &&
            sourceType(sourceTypes, entry.type)) {
            ++held;
        }
    }
    return (held == recorded) ? Result{Status::Ok} : compiledUnitRefused(CompilationStatus::Source);
}

}  // namespace

CompiledModuleSet::CompiledModuleSet(const Modules& table, const Configuration& config, MemoryResource* memRes_) :
    memRes{memRes_},
    modules{memRes_} {
    ModuleInstances::create(table, config, &modules, memRes);
}

CompiledModuleSet::~CompiledModuleSet() {
    ModuleInstances::destroy(modules, memRes);
}

ConstArrayView<ModuleInstance> CompiledModuleSet::instances() const {
    return ConstArrayView<ModuleInstance>{modules.data(), modules.size()};
}

format::CompiledMetadataFlags compiledMetadataFlags() {
#ifdef RL5_BUILD_WITH_HALF_FLOATS
    return format::CompiledMetadataFlags::HalfFloats;
#else
    return format::CompiledMetadataFlags::None;
#endif
}

format::CompiledMetadataFlags compiledBuildNeeds(FloatingPointType floatingPointType) {
    return (floatingPointType == FloatingPointType::HalfFloat) ? format::CompiledMetadataFlags::HalfFloats
                                                               : format::CompiledMetadataFlags::None;
}

CompiledUnitResidence compiledMetadataOf(const Fragment& fragment, ConstArrayView<char>* bytes) {
    const n2io::ResidentImage* image = dna3::ext::image(&fragment);
    const n2io::Index* entry =
        n2io::indexTableOf(image)->get(units::compiledMetadata, 0u, fragment.assetId(), fragment.fragmentId());
    const CompiledUnitResidence residence = residenceOf(entry);
    if (residence == CompiledUnitResidence::Ready) {
        // A unit at another unit version is read as none: its layout is not this one.
        *bytes = (entry->version == format::CompiledMetadataUnit::version())
                     ? ConstArrayView<char>{image->get(entry->offset(image->get(0))), static_cast<std::size_t>(entry->size)}
                     : ConstArrayView<char>{};
    }
    return residence;
}

CompiledUnitResidence compiledUnitOf(const Fragment& fragment, UnitType compiledUnitType, n2io::UnitId id) {
    return residenceOf(
        n2io::indexTableOf(dna3::ext::image(&fragment))->get(compiledUnitType, id, fragment.assetId(), fragment.fragmentId()));
}

n2io::UnitKey slotTableKeyOf(const format::CompiledSlotTable& table, n2io::VersionType fileVersion) {
    for (const IdTable& idTable : kIdTables) {
        const bool space = (idTable.space == table.space) || (companionOf(idTable.space) == table.space);
        if ((idTable.kind != table.objectType) || !space) {
            continue;
        }
        n2io::VersionType version{};
        if (!selectedUnitVersion<dna3::format::DNASchema>(idTable.unitType, fileVersion, &version)) {
            return n2io::UnitKey{};
        }
        return n2io::UnitKey{idTable.unitType, version, table.unitId};
    }
    return n2io::UnitKey{};
}

CheckedCompiledMetadata checkCompiledMetadata(const Fragment& fragment,
                                              ConstArrayView<char> bytes,
                                              ConstArrayView<ModuleInstance> modules,
                                              const CompiledSources& sources,
                                              const Configuration& config) {
    CheckedCompiledMetadata checked{Result{}, CompiledMetadataView{}};
    const CompiledMetadataView& view = checked.view;
    if (!readCompiledMetadata(bytes, &checked.view)) {
        checked.result = compiledUnitRefused(CompilationStatus::Damaged);
        return checked;
    }
    // A flag but the storage type's says nothing of which modules it touches: the whole form is refused.
    if ((static_cast<std::uint32_t>(view.unit->flags) & ~static_cast<std::uint32_t>(format::CompiledMetadataFlags::HalfFloats)) !=
        0u) {
        checked.result = compiledUnitRefused(CompilationStatus::Build);
        return checked;
    }
    Result& result = checked.result;
    result = checkModules(fragment, view.modules, modules);
    if (result.status == Status::Ok) {
        result = checkConfiguration(*view.unit, config);
    }
    if (result.status == Status::Ok) {
        result = checkSources(fragment, view, modules, sources);
    }
    if (result.status == Status::Ok) {
        result = checkUnitlessIds(fragment, view);
    }
    if (result.status == Status::Ok) {
        result = checkSlotTables(fragment, view);
    }
    return checked;
}

const format::CompiledModule* listedCompiledModule(const CompiledMetadataView& view, const ModuleMetadata& stated) {
    const auto listed = std::find_if(view.modules.begin(), view.modules.end(), [&stated](const format::CompiledModule& record) {
        return (record.compiledUnitType == stated.compiledUnitType) && (record.compiledFormat == stated.compiledFormat);
    });
    return (listed == view.modules.end()) ? nullptr : listed;
}

CompilationStatus listedModuleStatus(const CompiledMetadataView& view,
                                     const ComputeModule& computeModule,
                                     const Configuration& config) {
    const format::CompiledModule* listed = listedCompiledModule(view, computeModule.metadata());
    if (listed == nullptr) {
        return CompilationStatus::Damaged;
    }
    const FloatingPointType written = anyOf(view.unit->flags, format::CompiledMetadataFlags::HalfFloats)
                                          ? FloatingPointType::HalfFloat
                                          : FloatingPointType::Float;
    return computeModule.validate(config, CompiledModuleMetadata{listed->compiledFormat, listed->blockLayout, written});
}

CompilationStatus compiledModuleStatus(const ModuleMetadata& stated,
                                       const ModuleReading& reading,
                                       const CompiledModuleMetadata& listed) {
    const FloatingPointType floatingPointType = reading.floatingPointType;
    if (listed.compiledFormat != stated.compiledFormat) {
        return CompilationStatus::Damaged;
    }
    const bool otherType = compiledTypedValues(stated.compiledUnitType) && (listed.floatingPointType != floatingPointType);
    const bool halvesBuilt = anyOf(compiledMetadataFlags(), format::CompiledMetadataFlags::HalfFloats);
    const bool adapted =
        otherType && reading.adaptedStorage && ((floatingPointType != FloatingPointType::HalfFloat) || halvesBuilt);
    if (otherType && !adapted) {
        const bool built = (listed.floatingPointType != FloatingPointType::HalfFloat) || halvesBuilt;
        return built ? CompilationStatus::Configuration : CompilationStatus::Build;
    }
    const CompilationStatus layout = blockLayoutStatus(listed.blockLayout, reading);
    return (adapted && (layout == CompilationStatus::Ok)) ? CompilationStatus::Adapted : layout;
}

CompilationStatus blockLayoutStatus(std::uint16_t dumped, const ModuleReading& read) {
    if (dumped == read.laid) {
        return CompilationStatus::Ok;
    }
    const std::uint32_t differing = static_cast<std::uint32_t>(dumped ^ read.laid);
    return ((differing & ~std::uint32_t{read.adaptedFields}) == 0u) ? CompilationStatus::Adapted : CompilationStatus::BlockLayout;
}

ListedForm listedModule(const Fragment& fragment,
                        bool read,
                        const CheckedCompiledMetadata& checked,
                        const ComputeModule& computeModule,
                        const Configuration& config,
                        bool compiles) {
    const ListedForm nothing{UnitRepresentation::Source, CompilationStatus::Ok};
    const UnitType compiledUnitType = computeModule.metadata().compiledUnitType;
    if ((compiledUnitType == UnitType{}) || !read) {
        return nothing;
    }
    const CompilationStatus listed =
        checked.result ? listedModuleStatus(checked.view, computeModule, config) : CompilationStatus::Damaged;
    if (listed != CompilationStatus::Damaged) {
        return ListedForm{listingRestores(listed) ? UnitRepresentation::Compiled : UnitRepresentation::Source, listed};
    }
    const std::uint32_t numIds = numCompiledIdsOf(lodSetsOf(fragment).numChunks(), fragment);
    if (!listsModuleUnit(fragment, computeModule.metadata(), numIds)) {
        return compiles ? ListedForm{UnitRepresentation::Source, CompilationStatus::Source} : nothing;
    }
    return ListedForm{UnitRepresentation::Source, checked.result ? listed : static_cast<CompilationStatus>(checked.result.data)};
}

namespace {

// Whether the members of `composition` and their LOD maps are known: none is named, or the fragment naming it holds it.
bool membersKnown(const DNA& dna, PersistentId composition) {
    const CompositionState state = compositionStateOf(dna, composition);
    return (state == CompositionState::None) || (state == CompositionState::Held);
}

}  // namespace

RigLODMaps::RigLODMaps(const DNA& dna, PersistentId composition_, MemoryResource* memRes) :
    composition{composition_},
    numLODs{numLODsOf(dna, composition_)},
    held{membersKnown(dna, composition_)},
    pairings{memRes} {
    if (held && (composition != PersistentId{})) {
        pairings = lodPairingsOf(dna, composition, memRes);
    }
}

FragmentLODMap RigLODMaps::of(AssetId asset, std::uint32_t numDeclaredLODs) const {
    // No map is known: a fragment off the axis is read at every LOD it declares, the most a map can pair it with.
    if (!held && !onRigAxis(composition, asset)) {
        return FragmentLODMap{numDeclaredLODs, numDeclaredLODs, kSourceLODs, nullptr};
    }
    const std::uint32_t pairing = pairingOf(composition, pairings, asset);
    return FragmentLODMap{numLODs, numDeclaredLODs, pairing, memberLodsAt(pairings, pairing)};
}

// lodSetsOf states no chunk where the descriptor is not readable, so the LOD count is read where one is stated; a
// fragment stating none has no id the map is asked of.
EvaluatedIds::EvaluatedIds(const Fragment& fragment, const RigLODMaps& maps) :
    EvaluatedIds{
        fragment,
        maps.of(fragment.assetId(), (lodSetsOf(fragment).numChunks() == 0u) ? 0u : numDeclaredLODsOf(fragment.descriptor()))} {
}

EvaluatedIds::EvaluatedIds(const Fragment& fragment, const FragmentLODMap& lods_) :
    evaluatedFragment{&fragment},
    lodSets{lodSetsOf(fragment)},
    lods{lods_},
    numCompiledIds{numCompiledIdsOf(lodSets.numChunks(), fragment)},
    numEvaluatedIds{0u},
    firstUnevaluated{UINT32_MAX},
    lastUnevaluated{0u} {
    for (n2io::UnitId id = 0u; id < numCompiledIds; ++id) {
        if (lodsOf(lods, setAt(lodSets, id)) != 0u) {
            ++numEvaluatedIds;
            continue;
        }
        firstUnevaluated = std::min(firstUnevaluated, id);
        lastUnevaluated = id;
    }
}

namespace {

// Whether the manifest lists the Singleton unit of `fragment` of a module stating `stated` wherever the fragment lists a unit
// of its singletonUnitTypes: a restore reads none of those but through that unit.
bool singletonCovered(const Fragment& fragment, const ModuleMetadata& stated) {
    if (stated.compiledSingletonUnitType == UnitType{}) {
        return true;
    }
    const bool listsSource = std::any_of(stated.singletonUnitTypes.begin(),
                                         stated.singletonUnitTypes.end(),
                                         [&fragment](UnitType type) { return static_cast<bool>(fragment.unit(type, 0u)); });
    return !listsSource || (compiledUnitOf(fragment, stated.compiledSingletonUnitType, 0u) != CompiledUnitResidence::Unlisted);
}

}  // namespace

Result checkRestoredWhole(const CheckedCompiledMetadata& checked,
                          ConstArrayView<ModuleInstance> modules,
                          const Configuration& stated,
                          const EvaluatedIds& ids) {
    const Fragment& fragment = ids.fragment();
    std::size_t numAdapted = 0u;
    for (const ModuleInstance& instance : modules) {
        const UnitType compiledUnitType = instance.computeModule->metadata().compiledUnitType;
        if ((compiledUnitType == UnitType{}) || (compiledModuleOf(modules, compiledUnitType) != &instance)) {
            continue;
        }
        const ListedForm form = listedModule(fragment,
                                             true,
                                             checked,
                                             *instance.computeModule,
                                             stated,
                                             compileReads(ids, instance.computeModule->metadata().unitTypes));
        if (!listingRestores(form.status)) {
            return compiledUnitRefused(form.status);
        }
        const bool whole = (form.representation != UnitRepresentation::Compiled) ||
                           (compiledIdCoverage(&checked.view, compiledUnitType, ids).whole &&
                            singletonCovered(fragment, instance.computeModule->metadata()));
        if (!whole) {
            return compiledUnitRefused(CompilationStatus::Source);
        }
        numAdapted += (form.status == CompilationStatus::Adapted) ? 1u : 0u;
    }
    return Result{Status::Ok, numAdapted};
}

bool listsUnitless(const CompiledMetadataView& view, UnitType compiledUnitType, n2io::UnitId id) {
    return std::binary_search(view.unitlessIds.begin(),
                              view.unitlessIds.end(),
                              format::CompiledUnitlessId{compiledUnitType, id},
                              unitlessBefore);
}

const format::CompiledSlotTable* listedSlotTable(const CompiledMetadataView& view,
                                                 n2io::UnitId unitId,
                                                 n2io::ObjectType objectType,
                                                 AddressSpace space) {
    const format::CompiledSlotTable key{unitId, objectType, space, 0u, 0u, 0u};
    const format::CompiledSlotTable* at = std::lower_bound(view.slotTables.begin(), view.slotTables.end(), key, slotTableBefore);
    return ((at != view.slotTables.end()) && !slotTableBefore(key, *at)) ? at : nullptr;
}

std::uint32_t numCompiledIdsOf(std::size_t numChunks, const Fragment& fragment) {
    return static_cast<std::uint32_t>(std::min<std::size_t>(numChunks, fragment.unitIdSpan()));
}

bool compileReads(const EvaluatedIds& ids, ConstArrayView<UnitType> unitTypes) {
    const auto read = [&ids](const n2io::Index& entry) { return ids.evaluates(entry.id); };
    return std::any_of(unitTypes.begin(), unitTypes.end(), [&ids, &read](UnitType type) {
        return anyOwnEntry(ids.fragment(), type, read);
    });
}

CompiledIdCoverage compiledIdCoverage(const CompiledMetadataView* view, UnitType compiledUnitType, const EvaluatedIds& ids) {
    const OwnListing listed = ownListingOf(ids.fragment(), compiledUnitType, ids);
    const std::uint32_t numHeld = (listed.numVersions == 1u) ? listed.numEvaluated : 0u;
    std::uint32_t numUnitless = 0u;
    if (view != nullptr) {
        for (const format::CompiledUnitlessId& unitless : view->unitlessIds) {
            numUnitless += ((unitless.compiledUnitType == compiledUnitType) && ids.evaluates(unitless.id)) ? 1u : 0u;
        }
    }
    return CompiledIdCoverage{listed.numBelow != 0u, (numHeld + numUnitless) == ids.numEvaluated()};
}

}  // namespace impl

}  // namespace rl5
