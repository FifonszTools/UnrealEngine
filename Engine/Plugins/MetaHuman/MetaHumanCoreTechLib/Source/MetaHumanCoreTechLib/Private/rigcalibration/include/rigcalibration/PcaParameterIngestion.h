// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// The consumer side of PcaParameterBlock: read the per-expression PCA parameters a DNA already
// carries, rather than re-deriving them with a geometric fit.
//
// There is deliberately no fallback. The two recoverable-looking cases — a block belonging to a
// different database, and no block at all — are both fatal, because a fit would quietly produce a
// rig that disagrees with the one the DNA describes, which is the failure this mechanism exists to
// remove. The caller's recovery is to convert or expand the DNA, not to re-solve it here.
//
// The core overload takes the expectation it validates against explicitly, so the validation can
// be exercised without loading a real database; the ModelData overload derives that expectation.

#pragma once

#include <carbon/common/Common.h>

#include <Eigen/Dense>

#include <map>
#include <memory>
#include <string>

namespace dna
{

class Reader;

} // namespace dna

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

class ModelData;

//! The per-expression parameters stored in @p reader's kPcaCurrentMetaDataKey metadata, validated
//! against @p expectedNameToParameterCount: every expected name must be present, no name outside
//! the expectation may be, and each vector's length must equal that model's parameter count.
//!
//! @p expectedNameToParameterCount is every expression of the database — which is every model
//! except the neutral and the skinning entry. Those two belong to the autorigger's map and not to
//! the calibration contract, and an unfiltered map fails much later inside UpdateExpressions as
//! "Input parameters must be the same as number of models", naming no key.
//!
//! Fatal, via CARBON_CRITICAL, when the block is absent, when its version_identifier is not
//! @p databaseVersionIdentifier, or when the shape above does not hold.
std::map<std::string, Eigen::VectorXf> ReadExpressionParametersFromDna(
    const dna::Reader* reader,
    const std::string& databaseVersionIdentifier,
    const std::map<std::string, int>& expectedNameToParameterCount);

//! As above, with the version identifier and the expected expressions taken from @p modelData.
std::map<std::string, Eigen::VectorXf> ReadExpressionParametersFromDna(
    const dna::Reader* reader,
    const std::shared_ptr<const ModelData>& modelData);

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
