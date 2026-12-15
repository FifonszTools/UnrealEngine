// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <dna3tools/Convert.h>
#include <dna3tools/Report.h>

#include <dna3/Fragment.h>

#include <pma/MemoryResource.h>

namespace dna3tools {

// False, reported as `importer`'s refusal, where a pass `config` asks for
// cannot run as stated.
bool importConfigGate(const char* importer, const ImportConfig* config);

// False, reported as `importer`'s refusal, where `fragment` states LOD sets
// other than dna3algo::setLODRanges's standard sets of its numLODs: the
// imports write each LOD's entries at the chunks the standard sets place
// them. A fragment stating no set passes.
bool importTargetGate(const char* importer, const dna3::Fragment& fragment);

// The passes `config` asks for, over the fragment an import has merged its
// file into; false when a pass refuses, the pruning's refusal reported.
bool runImportPasses(dna3::Fragment& fragment, const ImportConfig* config, Report& report, pma::MemoryResource* memRes);

}  // namespace dna3tools
