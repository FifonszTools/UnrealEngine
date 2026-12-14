// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/riglogic/CompiledUnits.h"

#include "riglogic5/compiledunits/CompiledContentCheck.h"
#include "riglogic5/compiledunits/CompiledMetadataCheck.h"
#include "riglogic5/compiledunits/CompiledUnitWriter.h"
#include "riglogic5/compiledunits/CompiledUnitsInstantiations.h"
#include "riglogic5/compiledunits/CompiledUnitsSchema.h"
#include "riglogic5/riglogic/ConfigurationValidator.h"
#include "riglogic5/system/simd/Utils.h"

#include <dna3/DNA.h>
#include <dna3/ExtensionImpl.h>

#include <n2io/Insert.h>
#include <n2io/Manifest.h>
#include <n2io/Schema.h>

#include <pma/PolyAllocator.h>

namespace rl5 {

namespace {

class CompiledUnitsImpl final
    : public dna3::ext::FragmentExtensionImpl<format::CompiledUnitsSchema, CompiledUnits, dna3::format::DNASchema> {
public:
    using FragmentExtensionImpl::FragmentExtensionImpl;
};

// `check` (Result(const Fragment&, ConstArrayView<char>), the compiled-metadata unit's bytes) of each fragment of `dna`
// whose compiled-metadata unit is Ready: its first status not Ok, NotResident at a unit listed and not Ready, else Ok
// with the sum of the checks' Ok `data`.
template<class TCheck>
Result checkEachReady(const DNA& dna, TCheck check) {
    std::size_t sum = 0u;
    for (const Fragment* fragment : dna.fragments()) {
        ConstArrayView<char> bytes{};
        const impl::CompiledUnitResidence residence = impl::compiledMetadataOf(*fragment, &bytes);
        if (residence == impl::CompiledUnitResidence::NotReady) {
            return Status::NotResident;
        }
        if (residence != impl::CompiledUnitResidence::Ready) {
            continue;
        }
        const Result checked = check(*fragment, bytes);
        if (checked.status != Status::Ok) {
            return checked;
        }
        sum += checked.data;
    }
    return Result{Status::Ok, sum};
}

}  // namespace

CompiledUnits::~CompiledUnits() = default;

CompiledUnits* CompiledUnits::create(Fragment* base, MemoryResource* memRes) {
    if (base == nullptr) {
        return nullptr;
    }
    return pma::PolyAllocator<CompiledUnitsImpl>{memRes}.newObject(base, memRes);
}

void CompiledUnits::destroy(const CompiledUnits* instance) {
    if (instance == nullptr) {
        return;
    }
    auto* impl = const_cast<CompiledUnitsImpl*>(static_cast<const CompiledUnitsImpl*>(instance));
    pma::PolyAllocator<CompiledUnitsImpl> alloc{impl->memRes()};
    alloc.deleteObject(impl);
}

Result CompiledUnits::validate(const DNA& dna,
                               const Modules& modules,
                               const Configuration* config,
                               CompiledUnitCheck check,
                               MemoryResource* memRes) {
    const Configuration defaults{};
    const Configuration& configuration = (config == nullptr) ? defaults : *config;
    const bool restore = (check == CompiledUnitCheck::Restore);
    if (restore &&
        (!ConfigurationValidator::validate(configuration) || (configuration.cpu.instructionSet == InstructionSet::Any))) {
        return Status::InvalidConfiguration;
    }
    // The modules are made under the resolved Configuration, never under a set this machine lacks; Restore hands each
    // module's `validate` the Configuration as stated.
    const Configuration running = resolved(configuration);
    const impl::CompiledModuleSet set{modules, running, memRes};
    const impl::CompiledSources sources = impl::compiledSources(set.instances());
    const Configuration& read = restore ? configuration : running;
    const auto metadataOf = [&set, &sources, &read](const Fragment& fragment, ConstArrayView<char> bytes) {
        return impl::checkCompiledMetadata(fragment, bytes, set.instances(), sources, read);
    };
    Result checked{};
    if (restore) {
        const impl::RigLODMaps lodMaps{dna, configuration.composition, memRes};
        checked = checkEachReady(dna, [&](const Fragment& fragment, ConstArrayView<char> bytes) -> Result {
            const impl::CheckedCompiledMetadata metadata = metadataOf(fragment, bytes);
            if (metadata.result.status != Status::Ok) {
                return metadata.result;
            }
            return impl::checkRestoredWhole(metadata, set.instances(), configuration, impl::EvaluatedIds{fragment, lodMaps});
        });
    } else {
        checked = checkEachReady(dna, [&metadataOf](const Fragment& fragment, ConstArrayView<char> bytes) -> Result {
            const Result accepted = metadataOf(fragment, bytes).result;
            return accepted ? Result{Status::Ok, 1u} : accepted;
        });
    }
    if ((checked.status != Status::Ok) || (check != CompiledUnitCheck::Content)) {
        return checked;
    }
    return impl::checkCompiledContent(dna, modules, running, set.instances(), sources, memRes);
}

}  // namespace rl5
