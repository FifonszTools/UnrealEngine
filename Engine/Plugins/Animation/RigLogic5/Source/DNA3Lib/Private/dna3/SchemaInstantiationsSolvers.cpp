// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Defs.h"
#include "dna3/Schema.h"
#include "dna3/SchemaDeclaration.h"

#include "n2io/Resize.h"

namespace n2io {
namespace impl {

template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::TwistIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::SwingIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::TransformConstraintIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::DirectionConstraintIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::RBFControlIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::RBFPoseIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::RBFSolverIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MLControlIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MLNetworkUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MLGatherUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MLWeightedSumUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MLControlScatterUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MLGraphIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MLTransformScatterUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MLOperationIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::TwistIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::SwingIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::TransformConstraintIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::DirectionConstraintIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::RBFControlIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::RBFPoseIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::RBFSolverIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MLControlIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MLNetworkUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MLGatherUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MLWeightedSumUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MLControlScatterUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MLGraphIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MLTransformScatterUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MLOperationIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::TwistIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::TwistIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::SwingIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::SwingIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::TransformConstraintIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::TransformConstraintIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::DirectionConstraintIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::DirectionConstraintIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::RBFControlIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::RBFControlIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::RBFPoseIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::RBFPoseIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::RBFSolverIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::RBFSolverIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MLControlIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MLControlIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MLNetworkUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MLNetworkUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MLGatherUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MLGatherUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MLWeightedSumUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MLWeightedSumUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MLControlScatterUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MLControlScatterUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MLGraphIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MLGraphIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MLTransformScatterUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MLTransformScatterUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MLOperationIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MLOperationIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::TwistIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::TwistIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::SwingIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::SwingIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::TransformConstraintIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::TransformConstraintIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::DirectionConstraintIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::DirectionConstraintIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::RBFControlIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::RBFControlIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::RBFPoseIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::RBFPoseIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::RBFSolverIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::RBFSolverIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MLControlIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MLControlIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MLNetworkUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MLNetworkUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MLGatherUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MLGatherUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MLWeightedSumUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MLWeightedSumUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MLControlScatterUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MLControlScatterUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MLGraphIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MLGraphIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MLTransformScatterUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MLTransformScatterUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MLOperationIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MLOperationIdTableUnit>(UnitCopyAcrossDispatcher&);

}  // namespace impl
}  // namespace n2io
