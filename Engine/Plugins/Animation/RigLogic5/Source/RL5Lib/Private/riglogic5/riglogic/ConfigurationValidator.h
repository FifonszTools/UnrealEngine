// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/types/Aliases.h"

#include <dna3/types/Objects.h>

#include <cstdint>

namespace rl5 {

struct ConfigurationValidator {
    // The Configuration over the DNA a rig is built from: valid by itself, the composition it names held by a
    // resident fragment, and a LOD count declared on the axis it names - what the rig reads once, at its create.
    // NotResident where the composition is Pending or, no fragment on the axis declaring a number of LODs, the descriptor of one
    // is not readable.
    static Status validate(const DNA& dna, const Configuration& config) {
        if (!validate(config)) {
            return Status::InvalidConfiguration;
        }
        const CompositionState composed = compositionStateOf(dna, config.composition);
        if (composed == CompositionState::Absent) {
            return Status::InvalidConfiguration;
        }
        if (composed == CompositionState::Pending) {
            return Status::NotResident;
        }
        if (numLODsOf(dna, config.composition) != 0u) {
            return Status::Ok;
        }
        for (const Fragment* fragment : dna.fragments()) {
            if (onRigAxis(config.composition, fragment->assetId()) && !descriptorReadable(*fragment)) {
                return Status::NotResident;
            }
        }
        return Status::InvalidConfiguration;
    }

    static bool validate(const Configuration& config) {
        if (static_cast<std::uint8_t>(config.cpu.instructionSet) > static_cast<std::uint8_t>(InstructionSet::NEON)) {
            return false;
        }
        if (static_cast<std::uint8_t>(config.cpu.floatingPointType) > static_cast<std::uint8_t>(FloatingPointType::HalfFloat)) {
            return false;
        }
        if (static_cast<std::uint8_t>(config.cpu.floatingPointModel) > static_cast<std::uint8_t>(FloatingPointModel::Fast)) {
            return false;
        }
        if (static_cast<std::uint8_t>(config.rotationType) > static_cast<std::uint8_t>(RotationType::Quaternions)) {
            return false;
        }
        if ((config.guiMapping != PersistentId{}) && (config.guiMapping.objectType() != dna3::objects::GUI)) {
            return false;
        }
        if ((config.composition != PersistentId{}) && (config.composition.objectType() != dna3::objects::Composition)) {
            return false;
        }
        // NaN fails `>= 0.0f` as well, which is the intent.
        return (config.translationPruningThreshold >= 0.0f) && (config.rotationPruningThreshold >= 0.0f) &&
               (config.scalePruningThreshold >= 0.0f);
    }
};

}  // namespace rl5
