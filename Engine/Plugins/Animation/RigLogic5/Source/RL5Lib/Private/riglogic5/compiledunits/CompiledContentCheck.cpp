// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/compiledunits/CompiledContentCheck.h"

#include "riglogic5/compiledunits/CompiledMetadataCheck.h"
#include "riglogic5/compiledunits/CompiledUnitWriter.h"
#include "riglogic5/riglogic/Plan.h"
#include "riglogic5/riglogic/RigLogic.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/ResidentUnits.h"

#include <dna3/DNA.h>
#include <dna3/ExtensionImpl.h>
#include <dna3/Fragment.h>
#include <dna3/Schema.h>

#include <n2io/Manifest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

namespace impl {

namespace {

bool sourceUnitsReady(const Fragment& fragment, ConstArrayView<UnitType> sourceTypes) {
    const n2io::ResidentImage* image = dna3::ext::image(&fragment);
    const n2io::IndexTable* table = n2io::indexTableOf(image);
    for (n2io::LengthType i = 0u; i < table->indices.length(); ++i) {
        const n2io::Index& entry = table->indices[i];
        if ((entry.assetId == fragment.assetId()) && (entry.fragmentId == fragment.fragmentId()) &&
            std::binary_search(sourceTypes.begin(), sourceTypes.end(), entry.type) &&
            (image->status(i) != n2io::UnitStatus::Ready)) {
            return false;
        }
    }
    return true;
}

// Whether `view` records the module `instance` dumped under the instruction set `config` states, a resolved
// Configuration, and its `validate` states Ok of the record under `config`: a compile reads the set (its lane widths and
// kernel tables lay the units out) and never the floating point model, which picks between kernels of one layout, so a
// unit recorded under another model is compared all the same.
bool cookedAsRun(const CompiledMetadataView& view, const ModuleInstance& instance, const Configuration& config) {
    const format::CompiledModule* listed = listedCompiledModule(view, instance.computeModule->metadata());
    return (listed != nullptr) && (listed->instructionSet == config.cpu.instructionSet) &&
           (listedModuleStatus(view, *instance.computeModule, config) == CompilationStatus::Ok);
}

// Whether `unit` records the pruning thresholds `config` states: a form recorded at others restores as it was compiled,
// and this rig, compiling at `config`'s, cannot compile it again to compare, neither the units it holds nor the ids it
// lists unitless, which the thresholds decide.
bool prunedAsRun(const format::CompiledMetadataUnit& unit, const Configuration& config) {
    return (unit.translationPruningThreshold == config.translationPruningThreshold) &&
           (unit.rotationPruningThreshold == config.rotationPruningThreshold) &&
           (unit.scalePruningThreshold == config.scalePruningThreshold);
}

// The ids `view` lists unitless of a module of `instances`: each a claim a dump decides at the thresholds `view` records
// alone.
std::size_t numRegisteredUnitlessIds(const CompiledMetadataView& view, ConstArrayView<ModuleInstance> instances) {
    std::size_t numIds = 0u;
    for (const format::CompiledUnitlessId& unitless : view.unitlessIds) {
        numIds += (compiledModuleOf(instances, unitless.compiledUnitType) != nullptr) ? 1u : 0u;
    }
    return numIds;
}

// The bytes the manifest entry `entry` of `image`, a Ready unit, names.
ConstArrayView<char> unitBytes(const n2io::ResidentImage* image, const n2io::Index& entry) {
    return ConstArrayView<char>{image->get(entry.offset(image->get(0))), static_cast<std::size_t>(entry.size)};
}

// Whether the column of T whose Array header is `field` bytes into `unit` holds the elements its header states inside
// `unit`, the first at an address T's alignment admits.
template<typename T>
bool columnWithin(ConstArrayView<char> unit, std::size_t field) {
    if (unit.size() < field + sizeof(n2io::Array<T>)) {
        return false;
    }
    n2io::RelOffType relOffset = 0;
    n2io::LengthType length = 0u;
    std::memcpy(&relOffset, unit.data() + field + offsetof(n2io::Array<T>, relOffset), sizeof(relOffset));
    std::memcpy(&length, unit.data() + field + offsetof(n2io::Array<T>, numElements), sizeof(length));
    if (length == 0u) {
        return true;
    }
    if ((relOffset < -static_cast<std::int64_t>(field)) || (relOffset > static_cast<std::int64_t>(unit.size() - field))) {
        return false;
    }
    const std::size_t at = static_cast<std::size_t>(static_cast<std::int64_t>(field) + relOffset);
    return ((reinterpret_cast<std::uintptr_t>(unit.data() + at) % alignof(T)) == 0u) &&
           (length <= (unit.size() - at) / sizeof(T));
}

// Whether each LOD column of `fragment`'s descriptor holds the elements it states inside the descriptor's bytes: the
// copy reads every column by its stated length over bytes no layout check has bounded, `lodGaps` whatever
// `lodGapLengths` holds. The entry asked is the one the accessors read; where none is listed they read no column.
bool lodColumnsWithinDescriptor(const Fragment& fragment) {
    using DescriptorUnit = dna3::format::DescriptorUnit;
    const n2io::ResidentImage* image = dna3::ext::image(&fragment);
    const n2io::Index* entry =
        n2io::indexTableOf(image)->get(n2io::UnitKey{dna3::units::descriptor, DescriptorUnit::version(), 0u},
                                       fragment.assetId(),
                                       fragment.fragmentId());
    if (entry == nullptr) {
        return true;
    }
    const ConstArrayView<char> unit = unitBytes(image, *entry);
    return columnWithin<dna3::LODRange>(unit, offsetof(DescriptorUnit, lodSpans)) &&
           columnWithin<std::uint32_t>(unit, offsetof(DescriptorUnit, lodGapOffsets)) &&
           columnWithin<std::uint32_t>(unit, offsetof(DescriptorUnit, lodGapLengths)) &&
           columnWithin<dna3::LODRange>(unit, offsetof(DescriptorUnit, lodGaps));
}

template<typename TFrom, typename TTo>
bool copyColumn(const TFrom& from, TTo to) {
    if (!to.resize(from.length(), n2io::Propagation::Off)) {
        return false;
    }
    for (n2io::LengthType i = 0u; i < from.length(); ++i) {
        to[i] = from[i];
    }
    return true;
}

// Whether `twin` now holds the LOD sets of `fragment`: its descriptor's LOD columns as they are and the number of LODs it
// declares to a create, read where `fragment`'s descriptor is readable (where it is not, `fragment` holds none and so
// does `twin`): a module's dump holds its chunks to the set the fragment it writes to holds for the unit's id. False,
// nothing copied, where a column states more elements than the descriptor holds.
bool copyLODSets(const Fragment& fragment, Fragment* twin) {
    if (!descriptorReadable(fragment)) {
        return true;
    }
    if (!lodColumnsWithinDescriptor(fragment)) {
        return false;
    }
    const auto from = fragment.descriptor();
    auto to = twin->descriptor();
    return to.setNumLODs(numDeclaredLODsOf(fragment)) && copyColumn(from.lodSpans(), to.lodSpans()) &&
           copyColumn(from.lodGapOffsets(), to.lodGapOffsets()) && copyColumn(from.lodGapLengths(), to.lodGapLengths()) &&
           copyColumn(from.lodGaps(), to.lodGaps());
}

}  // namespace

Result checkCompiledContent(const DNA& dna,
                            const Modules& modules,
                            const Configuration& config,
                            ConstArrayView<ModuleInstance> instances,
                            const CompiledSources& sources,
                            MemoryResource* memRes) {
    for (const Fragment* fragment : dna.fragments()) {
        if (!sourceUnitsReady(*fragment, sources.types.view())) {
            return Status::NotResident;
        }
    }
    const ScopedPtr<Modules, FactoryDestroy<Modules>> fromSource{Modules::create(memRes)};
    ModuleInstances::copyFromSource(modules, fromSource.get());
    const ScopedPtr<RigLogic, FactoryDestroy<RigLogic>> rig{RigLogic::create(dna, *fromSource, &config, memRes)};
    if (rig.get() == nullptr) {
        return Status::NotResident;
    }
    std::size_t uncompared = 0u;
    for (const Fragment* fragment : dna.fragments()) {
        ConstArrayView<char> metadata{};
        CompiledMetadataView view{};
        const bool read =
            (compiledMetadataOf(*fragment, &metadata) == CompiledUnitResidence::Ready) && readCompiledMetadata(metadata, &view);
        const bool compared = read && prunedAsRun(*view.unit, config);
        // The dump the rig makes of this fragment, into a fragment of its identity holding nothing but its LOD sets,
        // clean: the units a create writes are Dirty, and a dump refuses a Dirty source unit.
        const ScopedPtr<Fragment, FactoryDestroy<Fragment>> twin{
            Fragment::create(fragment->databaseId(), fragment->assetId(), fragment->fragmentId(), memRes)};
        const ScopedPtr<CompiledUnits, FactoryDestroy<CompiledUnits>> attached{CompiledUnits::create(twin.get(), memRes)};
        // A dump the rig refuses writes no unit the image's could equal. A fragment whose metadata is not read leaves
        // each of its compiled units uncompared.
        if (read && (!copyLODSets(*fragment, twin.get()) || (twin->clean().status != dna3::Status::Ok) ||
                     (RigLogicAccess::dump(*rig, *fragment, twin.get()).status != Status::Ok))) {
            return compiledUnitRefused(CompilationStatus::Content);
        }
        const n2io::ResidentImage* image = dna3::ext::image(fragment);
        const n2io::IndexTable* table = n2io::indexTableOf(image);
        const n2io::ResidentImage* twinImage = dna3::ext::image(twin.get());
        const n2io::IndexTable* twinTable = n2io::indexTableOf(twinImage);
        for (n2io::LengthType i = 0u; i < table->indices.length(); ++i) {
            const n2io::Index& entry = table->indices[i];
            const ModuleInstance* registered = compiledModuleOf(instances, entry.type);
            if ((registered == nullptr) || (entry.assetId != fragment->assetId()) ||
                (entry.fragmentId != fragment->fragmentId())) {
                continue;
            }
            if (!compared || (image->status(i) != n2io::UnitStatus::Ready) || !cookedAsRun(view, *registered, config)) {
                ++uncompared;
                continue;
            }
            const n2io::Index* written =
                twinTable->get(n2io::UnitKey{entry.type, entry.version, entry.id}, twin->assetId(), twin->fragmentId());
            const ConstArrayView<char> held = unitBytes(image, entry);
            const ConstArrayView<char> made = (written == nullptr) ? ConstArrayView<char>{} : unitBytes(twinImage, *written);
            if ((written == nullptr) || (made.size() != held.size()) ||
                (std::memcmp(made.data(), held.data(), held.size()) != 0)) {
                return compiledUnitRefused(CompilationStatus::Content);
            }
        }
        // The other side: a unit the dump writes that the image lists none of is uncompared, and a finding where the
        // image lists its id unitless; uncompared, that id is counted once, among the unitless ids below.
        for (n2io::LengthType i = 0u; i < twinTable->indices.length(); ++i) {
            const n2io::Index& entry = twinTable->indices[i];
            if ((compiledModuleOf(instances, entry.type) == nullptr) ||
                (table->get(n2io::UnitKey{entry.type, entry.version, entry.id}, fragment->assetId(), fragment->fragmentId()) !=
                 nullptr)) {
                continue;
            }
            const bool unitless = listsUnitless(view, entry.type, entry.id);
            if (compared && unitless) {
                return compiledUnitRefused(CompilationStatus::Content);
            }
            uncompared += unitless ? 0u : 1u;
        }
        uncompared += (read && !compared) ? numRegisteredUnitlessIds(view, instances) : 0u;
    }
    return Result{Status::Ok, uncompared};
}

}  // namespace impl

}  // namespace rl5
