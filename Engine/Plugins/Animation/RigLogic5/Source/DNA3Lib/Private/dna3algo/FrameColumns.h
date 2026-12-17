// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The columns whose values are stated in a frame - the rig's space or a
// joint's own - walked once for the coordinate-system conversion and the
// whole-rig transform's rigid part alike.

#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"

#include <dna3/Fragment.h>
#include <dna3/views/BlendShapeTargetProxy.h>
#include <dna3/views/BlendShapeTargets.h>
#include <dna3/views/DeltaBlockProxy.h>
#include <dna3/views/DeltaBlocks.h>
#include <dna3/views/DirectionConstraints.h>
#include <dna3/views/Joints.h>
#include <dna3/views/MeshGeometries.h>
#include <dna3/views/MeshGeometryProxy.h>
#include <dna3/views/RBFSolvers.h>
#include <dna3/views/SplitJoints.h>
#include <dna3/views/Swings.h>
#include <dna3/views/TransformConstraints.h>
#include <dna3/views/Twists.h>

#include <n2io/Buffer.h>
#include <n2io/TypeDefs.h>

#include <cstdint>

namespace dna3algo {
namespace impl {

// What a column of the walk holds; a visitor overloads on it.
struct RigPoints {};        // points of the rig's space
struct RigDirections {};    // directions of the rig's space: they turn with it and never shift
struct JointDirections {};  // directions of a joint's own frame
struct TwistAxes {};
struct ListedAttributes {};  // the attributes a constraint entry lists
struct Offsets {};           // constraint offset records
struct JointTranslations {};
struct JointRotations {};
struct JointScales {};
struct SplitJointRotations {};

// One solver's row table through its view: its tags and its cells, as a
// delta block's proxy hands a block's.
template<typename TSolvers>
struct SolverRows {
    TSolvers solvers;
    n2io::LengthType solver;

    auto attributes() const -> decltype(solvers.attributes()[solver]) {
        return solvers.attributes()[solver];
    }

    auto deltas() const -> decltype(solvers.deltas()[solver]) {
        return solvers.deltas()[solver];
    }
};

template<typename TSolvers>
SolverRows<TSolvers> solverRows(TSolvers solvers, n2io::LengthType solver) {
    return SolverRows<TSolvers>{solvers, solver};
}

// Whose a row table is: a delta block's rows are outputs, a solver's the
// rows it reads its joints through.
enum class RowReading {
    Outputs,
    Drivers,
};

// Every column stated in a frame, handed to `visitor` in one order: per
// resident chunk the joint neutral translations, rotations and scales
// (`tagged`, with the fetch of the table's ids and the records' tags), each
// mesh's positions, normals and faces, blend-shape target deltas, the RBF
// solver twist axes, the constraint attribute lists, offsets and direction
// vectors, the twists' per-sign weights (ahead of that table's axes: a
// twist's weights swap on its SOURCE axis) and axes, the swing axes and
// every sparse row table (`rows`, with its reading, its tags, its column
// count, the fetch of its joint ids and the fetch of the table, whose
// `attributes()` and `deltas()` are its tags and cells); once per rig the split joint
// rotations. A column is existence-checked through the read-only handle and
// handed over only when it holds an element - a constraint's lists each by
// its own, a mesh's faces when either face column does, a twist's weights
// when the table holds an axis to swap them by as well - while a row
// table's shape is handed over with every table, ahead of its rows. A fetch
// reads through `fragment`: mutable under a mutable one, where the fetch
// alone marks its unit Dirty; the fetch of ids is read-only. A visitor's
// false stops the walk and is returned.
template<typename TFragment, typename TVisitor>
bool forEachFrameColumn(TFragment& fragment, const pma::Vector<std::uint32_t>& residentIds, TVisitor visitor) {
    const dna3::Fragment& cfrag = fragment;
    for (const auto chunk : residentIds) {
        const auto jointIds = [&cfrag, chunk] { return cfrag.joints(chunk).ids(); };
        if (cfrag.joints(chunk).neutralTranslations().length() != 0u &&
            !visitor.tagged(JointTranslations{},
                            jointIds,
                            cfrag.joints(chunk).neutralTranslationAttributes(),
                            [&fragment, chunk] { return fragment.joints(chunk).neutralTranslations(); })) {
            return false;
        }
        if (cfrag.joints(chunk).neutralRotations().length() != 0u &&
            !visitor.tagged(JointRotations{}, jointIds, cfrag.joints(chunk).neutralRotationAttributes(), [&fragment, chunk] {
                return fragment.joints(chunk).neutralRotations();
            })) {
            return false;
        }
        if (cfrag.joints(chunk).neutralScales().length() != 0u &&
            !visitor.tagged(JointScales{}, jointIds, cfrag.joints(chunk).neutralScaleAttributes(), [&fragment, chunk] {
                return fragment.joints(chunk).neutralScales();
            })) {
            return false;
        }

        const auto meshes = cfrag.meshGeometries(chunk).geometries();
        const auto numMeshes = meshes.length();
        for (n2io::LengthType m = 0; m < numMeshes; ++m) {
            const auto mesh = meshes[m];
            if (mesh.positions().length() != 0u && !visitor.column(RigPoints{}, [&fragment, chunk, m] {
                    return fragment.meshGeometries(chunk).geometries()[m].positions();
                })) {
                return false;
            }
            if (mesh.normals().length() != 0u && !visitor.column(RigDirections{}, [&fragment, chunk, m] {
                    return fragment.meshGeometries(chunk).geometries()[m].normals();
                })) {
                return false;
            }
            if ((mesh.faceOffsets().length() != 0u || mesh.faceLengths().length() != 0u) &&
                !visitor.faces(mesh, [&fragment, chunk, m] { return fragment.meshGeometries(chunk).geometries()[m]; })) {
                return false;
            }
        }

        const auto targets = cfrag.blendShapeTargets(chunk).targets();
        const auto numTargets = targets.length();
        for (n2io::LengthType t = 0; t < numTargets; ++t) {
            if (targets[t].deltas().length() != 0u && !visitor.column(RigDirections{}, [&fragment, chunk, t] {
                    return fragment.blendShapeTargets(chunk).targets()[t].deltas();
                })) {
                return false;
            }
        }

        if (cfrag.rbfSolvers(chunk).axes().length() != 0u &&
            !visitor.column(TwistAxes{}, [&fragment, chunk] { return fragment.rbfSolvers(chunk).axes(); })) {
            return false;
        }

        const auto transformLists = cfrag.transformConstraints(chunk).attributes();
        const auto numTransforms = transformLists.length();
        for (n2io::LengthType s = 0; s < numTransforms; ++s) {
            if (transformLists[s].length() != 0u && !visitor.column(ListedAttributes{}, [&fragment, chunk, s] {
                    return fragment.transformConstraints(chunk).attributes()[s];
                })) {
                return false;
            }
        }
        const auto aimLists = cfrag.directionConstraints(chunk).attributes();
        const auto numAims = aimLists.length();
        for (n2io::LengthType s = 0; s < numAims; ++s) {
            if (aimLists[s].length() != 0u && !visitor.column(ListedAttributes{}, [&fragment, chunk, s] {
                    return fragment.directionConstraints(chunk).attributes()[s];
                })) {
                return false;
            }
        }
        const auto targetOffsets = cfrag.transformConstraints(chunk).targetOffsets();
        const auto numEntries = targetOffsets.length();
        for (n2io::LengthType s = 0; s < numEntries; ++s) {
            if (targetOffsets[s].length() != 0u && !visitor.column(Offsets{}, [&fragment, chunk, s] {
                    return fragment.transformConstraints(chunk).targetOffsets()[s];
                })) {
                return false;
            }
        }
        if (cfrag.transformConstraints(chunk).offsets().length() != 0u &&
            !visitor.column(Offsets{}, [&fragment, chunk] { return fragment.transformConstraints(chunk).offsets(); })) {
            return false;
        }
        if (cfrag.directionConstraints(chunk).offsets().length() != 0u &&
            !visitor.column(Offsets{}, [&fragment, chunk] { return fragment.directionConstraints(chunk).offsets(); })) {
            return false;
        }
        if (cfrag.directionConstraints(chunk).aimVectors().length() != 0u &&
            !visitor.column(JointDirections{},
                            [&fragment, chunk] { return fragment.directionConstraints(chunk).aimVectors(); })) {
            return false;
        }
        if (cfrag.directionConstraints(chunk).upVectors().length() != 0u &&
            !visitor.column(JointDirections{}, [&fragment, chunk] { return fragment.directionConstraints(chunk).upVectors(); })) {
            return false;
        }
        if (cfrag.directionConstraints(chunk).worldUpVectors().length() != 0u &&
            !visitor.column(JointDirections{},
                            [&fragment, chunk] { return fragment.directionConstraints(chunk).worldUpVectors(); })) {
            return false;
        }

        if (cfrag.twists(chunk).blendWeights().length() != 0u && cfrag.twists(chunk).axes().length() != 0u &&
            !visitor.twistWeights(cfrag.twists(chunk).axes(), cfrag.twists(chunk).blendWeights(), [&fragment, chunk] {
                return fragment.twists(chunk).blendWeights();
            })) {
            return false;
        }
        if (cfrag.twists(chunk).axes().length() != 0u &&
            !visitor.column(TwistAxes{}, [&fragment, chunk] { return fragment.twists(chunk).axes(); })) {
            return false;
        }
        if (cfrag.swings(chunk).axes().length() != 0u &&
            !visitor.column(TwistAxes{}, [&fragment, chunk] { return fragment.swings(chunk).axes(); })) {
            return false;
        }

        const auto blocks = cfrag.deltaBlocks(chunk).blocks();
        const auto numBlocks = blocks.length();
        for (n2io::LengthType b = 0; b < numBlocks; ++b) {
            const auto block = blocks[b];
            if (!visitor.shape([&cfrag, &block] { return deltaBlockShapesValid(cfrag, block); })) {
                return false;
            }
            const auto attributes = block.attributes();
            if (attributes.length() != 0u && !visitor.rows(
                                                 RowReading::Outputs,
                                                 attributes,
                                                 block.controlIds().length(),
                                                 [&cfrag, chunk, b] { return cfrag.deltaBlocks(chunk).blocks()[b].jointIds(); },
                                                 [&fragment, chunk, b] { return fragment.deltaBlocks(chunk).blocks()[b]; })) {
                return false;
            }
        }
        const auto solvers = cfrag.rbfSolvers(chunk);
        if (!visitor.shape([&solvers] { return driverRowShapesValid(solvers); })) {
            return false;
        }
        const auto numSolvers = solvers.ids().length();
        for (n2io::LengthType s = 0; s < numSolvers; ++s) {
            const auto attributes = rowOf(solvers.attributes(), s);
            const auto numPoses = rowOf(solvers.rbfPoseIds(), s).length();
            const auto numColumns =
                withoutDeltas(attributes.length(), numPoses, rowOf(solvers.deltas(), s).length()) ? 0u : numPoses;
            if (attributes.length() != 0u && !visitor.rows(
                                                 RowReading::Drivers,
                                                 attributes,
                                                 numColumns,
                                                 [&cfrag, chunk, s] { return rowOf(cfrag.rbfSolvers(chunk).jointIds(), s); },
                                                 [&fragment, chunk, s] { return solverRows(fragment.rbfSolvers(chunk), s); })) {
                return false;
            }
        }
    }

    return cfrag.splitJoints().rotations().length() == 0u || visitor.tagged(
                                                                 SplitJointRotations{},
                                                                 [&cfrag] { return cfrag.splitJoints().ids(); },
                                                                 cfrag.splitJoints().rotationAttributes(),
                                                                 [&fragment] { return fragment.splitJoints().rotations(); });
}

}  // namespace impl
}  // namespace dna3algo
