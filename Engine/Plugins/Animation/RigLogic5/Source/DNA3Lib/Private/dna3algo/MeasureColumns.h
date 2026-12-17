// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The columns a unit rescale writes - every value stored in one of the
// Descriptor's measures - walked once for the unit conversions and the
// whole-rig transform's scale alike.

#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"

#include <dna3/Fragment.h>
#include <dna3/views/BlendShapeTargetProxy.h>
#include <dna3/views/BlendShapeTargets.h>
#include <dna3/views/DeltaBlockProxy.h>
#include <dna3/views/DeltaBlocks.h>
#include <dna3/views/DirectionConstraints.h>
#include <dna3/views/JointVisualMetadata.h>
#include <dna3/views/Joints.h>
#include <dna3/views/MeshGeometries.h>
#include <dna3/views/MeshGeometryProxy.h>
#include <dna3/views/RBFSolvers.h>
#include <dna3/views/TransformConstraints.h>

#include <n2io/Buffer.h>
#include <n2io/TypeDefs.h>

#include <tdm/Types.h>

#include <cstdint>

namespace dna3algo {
namespace impl {

// The unit space of one row: a translation row is a length, a Euler
// rotation component an angle, any other row (a quaternion component, a
// scale row, a tag of no enumerator) dimensionless.
enum class RowSpace {
    Length,
    Angle,
    Dimensionless,
};

inline RowSpace rowSpaceOf(dna3::JointAttribute attribute) {
    if (familyHolds(kTranslationFamily, attribute)) {
        return RowSpace::Length;
    }
    return familyHolds(kEulerFamily, attribute) ? RowSpace::Angle : RowSpace::Dimensionless;
}

// The space a solver's distance is in: a Euclidean distance in its rows'
// one space - a length, an angle in the rotation measure, or dimensionless
// (an Invalid method and no rows read the same) - and Mixed across two;
// Quaternion, SwingAngle and TwistAngle measure radians whatever the
// rotation measure (Other).
enum class DistanceSpace {
    Angle,
    Length,
    Other,
    Mixed,
};

// A solver's cell of a configuration column; the Invalid enumerator past
// the authored cells.
template<typename T>
T cellOrInvalid(n2io::Buffer<const T> column, n2io::LengthType s) {
    return s < column.length() ? column[s] : T{};
}

inline DistanceSpace distanceSpaceOf(const dna3::RBFSolvers<dna3::ReadOnly>& solvers, n2io::LengthType s) {
    if (cellOrInvalid(solvers.distanceMethods(), s) != dna3::RBFDistanceMethod::Euclidean) {
        return DistanceSpace::Other;
    }
    const auto attributes = rowOf(solvers.attributes(), s);
    const auto numRows = attributes.length();
    if (numRows == 0u) {
        return DistanceSpace::Other;
    }
    const auto space = rowSpaceOf(attributes[0]);
    for (n2io::LengthType row = 1; row < numRows; ++row) {
        if (rowSpaceOf(attributes[row]) != space) {
            return DistanceSpace::Mixed;
        }
    }
    if (space == RowSpace::Length) {
        return DistanceSpace::Length;
    }
    return space == RowSpace::Angle ? DistanceSpace::Angle : DistanceSpace::Other;
}

// What a rescale of `space` by f writes into a solver's stored radius: f
// raised to halfPowers / 2, 0 keeping it. The kernel reads the distance d
// against the radius as exp(-d / r^2) for the Gaussian, as d / r for every
// other. The rescale moves d by f^p - p is 1 where d is in `space`, else 0
// - and an angle rescale moves the reading of a stored radius by 1 / f
// (q = 1, else 0), so r needs f^(p + q), a Gaussian's f^(p / 2 + q). An
// automatic radius moves as d does, which no Gaussian with p = 1 survives:
// such a solver refuses the rescale, as a Mixed one does under both.
struct RadiusRule {
    bool refused;
    std::uint32_t halfPowers;
};

inline RadiusRule radiusRuleOf(const dna3::RBFSolvers<dna3::ReadOnly>& solvers, n2io::LengthType s, DistanceSpace space) {
    const auto distanceSpace = distanceSpaceOf(solvers, s);
    if (distanceSpace == DistanceSpace::Mixed) {
        return RadiusRule{true, 0u};
    }
    const std::uint32_t reading = space == DistanceSpace::Angle ? 2u : 0u;
    if (distanceSpace != space) {
        return RadiusRule{false, reading};
    }
    if (cellOrInvalid(solvers.functionTypes(), s) != dna3::RBFFunctionType::Gaussian) {
        return RadiusRule{false, 2u + reading};
    }
    return RadiusRule{cellOrInvalid(solvers.automaticRadiusModes(), s) == dna3::AutomaticRadiusMode::On, 1u + reading};
}

// Whether a rescale of `space` writes a radius of `solvers`.
inline bool anyRadiusOf(const dna3::RBFSolvers<dna3::ReadOnly>& solvers, DistanceSpace space) {
    const auto length = solvers.radii().length();
    for (n2io::LengthType s = 0; s < length; ++s) {
        const RadiusRule rule = radiusRuleOf(solvers, s, space);
        if (!rule.refused && rule.halfPowers != 0u) {
            return true;
        }
    }
    return false;
}

// Whether a rescale of `space` finds its row tables sound to rescale:
// every delta block and solver of its shape (deltaBlockShapesValid,
// driverRowShapesValid) and no solver's radius rule refused under it. A rescale
// that skipped one would publish the new scale over unconverted rows.
bool rowTablesRescalable(const dna3::Fragment& fragment, DistanceSpace space, const pma::PolyAllocator<char>& alloc);

// Every delta block and RBF solver of one chunk holding a row and a column
// (a solver its deltas too),
// handed to `visitor.rows` with the table's tags, its column count, the
// `family` asked for (the translation or the Euler one) and its matrix's
// fetch.
template<typename TFragment, typename TVisitor>
bool forEachFamilyRows(TFragment& fragment, std::uint32_t chunk, std::uint32_t family, TVisitor& visitor) {
    const dna3::Fragment& cfrag = fragment;
    const auto blocks = cfrag.deltaBlocks(chunk).blocks();
    const auto numBlocks = blocks.length();
    for (n2io::LengthType b = 0; b < numBlocks; ++b) {
        const auto block = blocks[b];
        const auto attributes = block.attributes();
        const auto numColumns = block.controlIds().length();
        if (attributes.length() != 0u && numColumns != 0u && !visitor.rows(attributes, numColumns, family, [&fragment, chunk, b] {
                return fragment.deltaBlocks(chunk).blocks()[b].deltas();
            })) {
            return false;
        }
    }
    const auto solvers = cfrag.rbfSolvers(chunk);
    const auto numSolvers = solvers.ids().length();
    for (n2io::LengthType s = 0; s < numSolvers; ++s) {
        const auto attributes = rowOf(solvers.attributes(), s);
        const auto numPoses = rowOf(solvers.rbfPoseIds(), s).length();
        if (attributes.length() != 0u && numPoses != 0u &&
            !withoutDeltas(attributes.length(), numPoses, rowOf(solvers.deltas(), s).length()) &&
            !visitor.rows(attributes, numPoses, family, [&fragment, chunk, s] {
                return fragment.rbfSolvers(chunk).deltas()[s];
            })) {
            return false;
        }
    }
    return true;
}

// The kernel radii of one chunk's solvers when a rescale of `space` moves
// one of them, handed to `visitor.radii` with the table and the column's fetch.
template<typename TFragment, typename TVisitor>
bool visitRadii(TFragment& fragment, std::uint32_t chunk, DistanceSpace space, TVisitor& visitor) {
    const dna3::Fragment& cfrag = fragment;
    return !anyRadiusOf(cfrag.rbfSolvers(chunk), space) ||
           visitor.radii(cfrag.rbfSolvers(chunk), space, [&fragment, chunk] { return fragment.rbfSolvers(chunk).radii(); });
}

// Every constraint offset record column of one chunk, handed to
// `visitor.offsets`.
template<typename TFragment, typename TVisitor>
bool visitOffsets(TFragment& fragment, std::uint32_t chunk, TVisitor& visitor) {
    const dna3::Fragment& cfrag = fragment;
    const auto numEntries = cfrag.transformConstraints(chunk).targetOffsets().length();
    for (n2io::LengthType s = 0; s < numEntries; ++s) {
        if (cfrag.transformConstraints(chunk).targetOffsets()[s].length() != 0u &&
            !visitor.offsets([&fragment, chunk, s] { return fragment.transformConstraints(chunk).targetOffsets()[s]; })) {
            return false;
        }
    }
    if (cfrag.transformConstraints(chunk).offsets().length() != 0u &&
        !visitor.offsets([&fragment, chunk] { return fragment.transformConstraints(chunk).offsets(); })) {
        return false;
    }
    return cfrag.directionConstraints(chunk).offsets().length() == 0u ||
           visitor.offsets([&fragment, chunk] { return fragment.directionConstraints(chunk).offsets(); });
}

// Every length column, handed to `visitor` per resident chunk: joint
// neutral translations (every component a length whichever slot names it),
// mesh positions and blend-shape target deltas (`vectors`), the kernel
// radii of solvers whose distance is a length (`radii`), visual-metadata radii
// (`lengths`), the translation rows of the delta blocks and RBF solvers
// (`rows`) and the translation field of every constraint offset record
// (`offsets`). A column is existence-checked through the read-only handle
// and handed over only when it holds an element; `acquire` fetches it
// through `fragment` - mutable under a mutable one, the fetch alone
// marking its unit Dirty. A visitor's false stops the walk and is
// returned.
template<typename TFragment, typename TVisitor>
bool forEachLengthColumn(TFragment& fragment, const pma::Vector<std::uint32_t>& residentIds, TVisitor visitor) {
    const dna3::Fragment& cfrag = fragment;
    for (const auto chunk : residentIds) {
        if (cfrag.joints(chunk).neutralTranslations().length() != 0u &&
            !visitor.vectors([&fragment, chunk] { return fragment.joints(chunk).neutralTranslations(); })) {
            return false;
        }
        const auto numMeshes = cfrag.meshGeometries(chunk).geometries().length();
        for (n2io::LengthType m = 0; m < numMeshes; ++m) {
            if (cfrag.meshGeometries(chunk).geometries()[m].positions().length() != 0u &&
                !visitor.vectors([&fragment, chunk, m] { return fragment.meshGeometries(chunk).geometries()[m].positions(); })) {
                return false;
            }
        }
        const auto numTargets = cfrag.blendShapeTargets(chunk).targets().length();
        for (n2io::LengthType t = 0; t < numTargets; ++t) {
            if (cfrag.blendShapeTargets(chunk).targets()[t].deltas().length() != 0u &&
                !visitor.vectors([&fragment, chunk, t] { return fragment.blendShapeTargets(chunk).targets()[t].deltas(); })) {
                return false;
            }
        }
        if (!visitRadii(fragment, chunk, DistanceSpace::Length, visitor)) {
            return false;
        }
        if (cfrag.jointVisualMetadata(chunk).radii().length() != 0u &&
            !visitor.lengths([&fragment, chunk] { return fragment.jointVisualMetadata(chunk).radii(); })) {
            return false;
        }
        if (!forEachFamilyRows(fragment, chunk, kTranslationFamily, visitor) || !visitOffsets(fragment, chunk, visitor)) {
            return false;
        }
    }
    return true;
}

// The scale of every element of a column, of a radii column by the
// radiusRuleOf its solvers under `space`, and of the translation of every
// offset record.
void scaleFloats(n2io::Buffer<float> values, float factor);
void scaleRecords(n2io::Buffer<tdm::fvec3> records, float factor);
void scaleRadii(const dna3::RBFSolvers<dna3::ReadOnly>& solvers, DistanceSpace space, n2io::Buffer<float> radii, float factor);
void scaleOffsetTranslations(n2io::Buffer<dna3::TransformOffset> offsets, float factor);

// The rows of one sparse [rows x numColumns] matrix whose attribute is a
// component of `family`. Unit rescaling is per component, so a whole row
// scales across every column - sparse rows need no completeness.
// `acquireDeltas()` fetches the matrix on the first row that scales: a
// table with nothing to rescale is never marked Dirty.
template<class TAcquire>
void scaleRowFamily(n2io::Buffer<const dna3::JointAttribute> attributes,
                    n2io::LengthType numColumns,
                    std::uint32_t family,
                    float factor,
                    TAcquire acquireDeltas) {
    const auto numRows = attributes.length();
    n2io::Buffer<float> deltas;
    bool acquired = false;
    for (n2io::LengthType row = 0; row < numRows; ++row) {
        if (!familyHolds(family, attributes[row])) {
            continue;
        }
        if (!acquired) {
            deltas = acquireDeltas();
            acquired = true;
        }
        for (n2io::LengthType column = 0; column < numColumns; ++column) {
            deltas[row * numColumns + column] *= factor;
        }
    }
}

// Scales what it is handed in place by `factor` and never stops a walk: a
// radii column by the rule of its solvers under the space handed over, a
// row table in its rows of the family handed over alone.
struct ScaleColumns {
    float factor;

    template<typename TAcquire>
    bool vectors(TAcquire acquire) const {
        scaleRecords(acquire(), factor);
        return true;
    }

    template<typename TAcquire>
    bool lengths(TAcquire acquire) const {
        scaleFloats(acquire(), factor);
        return true;
    }

    template<typename TAcquire>
    bool radii(const dna3::RBFSolvers<dna3::ReadOnly>& solvers, DistanceSpace space, TAcquire acquire) const {
        scaleRadii(solvers, space, acquire(), factor);
        return true;
    }

    template<typename TAcquire>
    bool rows(n2io::Buffer<const dna3::JointAttribute> attributes,
              n2io::LengthType numColumns,
              std::uint32_t family,
              TAcquire acquire) const {
        scaleRowFamily(attributes, numColumns, family, factor, acquire);
        return true;
    }

    template<typename TAcquire>
    bool offsets(TAcquire acquire) const {
        scaleOffsetTranslations(acquire(), factor);
        return true;
    }
};

// Stops a walk at the first column it is handed that a rescale writes.
struct FirstLengthColumn {
    template<typename TAcquire>
    bool vectors(TAcquire) const {
        return false;
    }

    template<typename TAcquire>
    bool lengths(TAcquire) const {
        return false;
    }

    template<typename TAcquire>
    bool radii(const dna3::RBFSolvers<dna3::ReadOnly>&, DistanceSpace, TAcquire) const {
        return false;
    }

    template<typename TAcquire>
    bool rows(n2io::Buffer<const dna3::JointAttribute> attributes, n2io::LengthType, std::uint32_t family, TAcquire) const {
        return !anyRowOf(attributes, family);
    }

    template<typename TAcquire>
    bool offsets(TAcquire) const {
        return false;
    }
};

}  // namespace impl
}  // namespace dna3algo
