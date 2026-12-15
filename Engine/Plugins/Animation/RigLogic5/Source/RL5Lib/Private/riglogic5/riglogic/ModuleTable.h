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

// Defined here so RigLogic, a friend, reads the table without accessors in the public header.
struct Modules::Impl {
    MemoryResource* memRes;
    Vector<ModuleRegistration> registrations;
    Backend backend;
    Vector<BackendSelection> selections;
    // Whether `RigLogic::create` of the table asks `ComputeModule::restore` where it may: false in a copy
    // `ModuleInstances::copyFromSource` makes alone, whose rig compiles every unit from source at its create and
    // compiles none after. The rig keeps no copy of it: `RigLogic::compile` asks a restore wherever it may.
    bool restores;

    explicit Impl(MemoryResource* memRes_) :
        memRes{memRes_},
        registrations{memRes_},
        backend{kCPUBackend},
        selections{memRes_},
        restores{true} {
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

struct ModuleInstance {
    UnitType unitType;
    Backend backend;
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
        for (const ModuleRegistration* registration : table.pImpl->active(memRes)) {
            ComputeModule* computeModule = registration->creator(config, registration->context, memRes);
            if (computeModule != nullptr) {
                instances->push_back(ModuleInstance{registration->unitType,
                                                    registration->backend,
                                                    computeModule,
                                                    registration->creator,
                                                    registration->context,
                                                    registration->destroyer});
            }
        }
    }

    // `table`'s registrations and selections into the empty `copy`, whose rig asks no restore.
    static void copyFromSource(const Modules& table, Modules* copy) {
        copy->pImpl->registrations.assign(table.pImpl->registrations.begin(), table.pImpl->registrations.end());
        copy->pImpl->backend = table.pImpl->backend;
        copy->pImpl->selections.assign(table.pImpl->selections.begin(), table.pImpl->selections.end());
        copy->pImpl->restores = false;
    }

    static void destroy(const Vector<ModuleInstance>& instances, MemoryResource* memRes) {
        for (const ModuleInstance& instance : instances) {
            instance.destroyer(instance.computeModule, memRes);
        }
    }
};

}  // namespace rl5
