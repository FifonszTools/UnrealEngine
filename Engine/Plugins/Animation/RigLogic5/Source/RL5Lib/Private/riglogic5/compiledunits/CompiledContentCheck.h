// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledMetadataCheck.h"
#include "riglogic5/riglogic/CompiledUnits.h"
#include "riglogic5/riglogic/ModuleTable.h"
#include "riglogic5/types/Aliases.h"

namespace rl5 {

namespace impl {

// The Content check of `dna`, whose every Ready compiled-metadata unit the Metadata check accepted under `modules`
// (`instances` made of them under `config`, whose compiledSources are `sources`), as CompiledUnits::validate states it:
// Ok, or CompiledUnitRefused, Content, at the first unit whose bytes are not those a dump of the rig compiled from `dna`
// writes; NotResident where a source unit of a module is listed and not Ready, or no rig is made of `dna`.
Result checkCompiledContent(const DNA& dna,
                            const Modules& modules,
                            const Configuration& config,
                            ConstArrayView<ModuleInstance> instances,
                            const CompiledSources& sources,
                            MemoryResource* memRes);

}  // namespace impl

}  // namespace rl5
