// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/Aliases.h"

#include <algorithm>

namespace rl5 {

struct ModuleRegistration {
    UnitType unitType;
    Backend backend;
    ComputeModuleCreator creator;
    ComputeModuleDestroyer destroyer;
    const void* context;
};

struct BackendSelection {
    UnitType unitType;
    Backend backend;
};

struct RepresentationSelection {
    UnitType unitType;
    UnitRepresentation representation;
};

// Defined here so RigLogic, a friend, reads the table without accessors in the public header.
struct Modules::Impl {
    MemoryResource* memRes;
    Vector<ModuleRegistration> registrations;
    Backend backend;
    Vector<BackendSelection> selections;
    // The unit types set to a representation (`setRepresentation`), each once; every other type's is Compiled.
    Vector<RepresentationSelection> representations;

    explicit Impl(MemoryResource* memRes_) :
        memRes{memRes_},
        registrations{memRes_},
        backend{kCPUBackend},
        selections{memRes_},
        representations{memRes_} {
    }

    UnitRepresentation representationOf(UnitType unitType) const {
        for (const RepresentationSelection& selection : representations) {
            if (selection.unitType == unitType) {
                return selection.representation;
            }
        }
        return UnitRepresentation::Compiled;
    }

    // The registration a unit type runs: its selected backend's, else the CPU one; null when
    // neither is registered. A creator of the selected registration answering null registers
    // nothing: the unit type is not compiled, the CPU registration notwithstanding.
    const ModuleRegistration* selected(UnitType unitType) const {
        Backend chosen = backend;
        for (const auto& selection : selections) {
            if (selection.unitType == unitType) {
                chosen = selection.backend;
            }
        }
        const ModuleRegistration* cpu = nullptr;
        for (const auto& registration : registrations) {
            if (registration.unitType != unitType) {
                continue;
            }
            if (registration.backend == chosen) {
                return &registration;
            }
            if (registration.backend == kCPUBackend) {
                cpu = &registration;
            }
        }
        return cpu;
    }

    // One registration per unit type, in table order.
    Vector<const ModuleRegistration*> active(MemoryResource* memRes_) const {
        Vector<const ModuleRegistration*> result{memRes_};
        for (const auto& registration : registrations) {
            const ModuleRegistration* chosen = selected(registration.unitType);
            if ((chosen != nullptr) && (std::find(result.begin(), result.end(), chosen) == result.end())) {
                result.push_back(chosen);
            }
        }
        return result;
    }
};

// `representation`: the one the table stated for `unitType` at the rig's create (`Modules::setRepresentation`).
struct ModuleInstance {
    UnitType unitType;
    UnitType singletonUnitType;
    Backend backend;
    UnitRepresentation representation;
    ComputeModule* computeModule;
    ComputeModuleCreator creator;
    const void* context;
    ComputeModuleDestroyer destroyer;
};

// The modules a table runs: made in its order under `config`, one a registration `Modules::Impl::active` hands out
// whose creator makes one, and ended by `destroy` on the resource they were made on.
struct ModuleInstances {
    static void create(const Modules& table,
                       const Configuration& config,
                       Vector<ModuleInstance>* instances,
                       MemoryResource* memRes) {
        const auto active = table.pImpl->active(memRes);
        instances->reserve(instances->size() + active.size());
        for (const ModuleRegistration* registration : active) {
            ComputeModule* computeModule = registration->creator(config, registration->context, memRes);
            if (computeModule != nullptr) {
                const ModuleMetadata stated = computeModule->metadata();
                const bool readsSingleton = (stated.singletonUnitTypes.size() != 0u);
                instances->push_back(ModuleInstance{registration->unitType,
                                                    readsSingleton ? stated.compiledSingletonUnitType : UnitType{},
                                                    registration->backend,
                                                    table.pImpl->representationOf(registration->unitType),
                                                    computeModule,
                                                    registration->creator,
                                                    registration->context,
                                                    registration->destroyer});
            }
        }
    }

    // `table`'s registrations and selections into the empty `copy`, every registered unit type at Source: its rig asks no
    // restore.
    static void copyFromSource(const Modules& table, Modules* copy) {
        copy->pImpl->registrations.assign(table.pImpl->registrations.begin(), table.pImpl->registrations.end());
        copy->pImpl->backend = table.pImpl->backend;
        copy->pImpl->selections.assign(table.pImpl->selections.begin(), table.pImpl->selections.end());
        for (const ModuleRegistration& registration : table.pImpl->registrations) {
            copy->setRepresentation(registration.unitType, UnitRepresentation::Source);
        }
    }

    static void destroy(const Vector<ModuleInstance>& instances, MemoryResource* memRes) {
        for (const ModuleInstance& instance : instances) {
            instance.destroyer(instance.computeModule, memRes);
        }
    }
};

}  // namespace rl5
