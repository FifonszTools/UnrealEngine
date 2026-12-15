// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Defs.h"
#include "dna3/Schema.h"
#include "dna3/SchemaDeclaration.h"

#include "n2io/Resize.h"

namespace n2io {
namespace impl {

template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::ExpressionIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::SplitJointIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::PSDControlIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::PSDDefinitionIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::ExpressionPhaseMeshDeformationUnit>(
    UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::SplitMapIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::SplitMapMaskUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MixRegionIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::SkinTransferUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MixRegionSetIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::ExpressionPhaseIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::UVSetIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::ExpressionIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::SplitJointIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::PSDControlIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::PSDDefinitionIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::ExpressionPhaseMeshDeformationUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::SplitMapIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::SplitMapMaskUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MixRegionIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::SkinTransferUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MixRegionSetIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::ExpressionPhaseIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::UVSetIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::ExpressionIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::ExpressionIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::SplitJointIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::SplitJointIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::PSDControlIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::PSDControlIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::PSDDefinitionIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::PSDDefinitionIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::ExpressionPhaseMeshDeformationUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::ExpressionPhaseMeshDeformationUnit>(
    UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::SplitMapIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::SplitMapIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::SplitMapMaskUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::SplitMapMaskUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MixRegionIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MixRegionIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::SkinTransferUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::SkinTransferUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MixRegionSetIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MixRegionSetIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::ExpressionPhaseIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::UVSetIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::ExpressionPhaseIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::UVSetIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::ExpressionIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::ExpressionIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::SplitJointIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::SplitJointIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::PSDControlIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::PSDControlIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::PSDDefinitionIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::PSDDefinitionIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::ExpressionPhaseMeshDeformationUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::ExpressionPhaseMeshDeformationUnit>(
    UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::SplitMapIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::SplitMapIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::SplitMapMaskUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::SplitMapMaskUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MixRegionIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MixRegionIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::SkinTransferUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::SkinTransferUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MixRegionSetIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MixRegionSetIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::ExpressionPhaseIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::UVSetIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::ExpressionPhaseIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::UVSetIdTableUnit>(UnitCopyAcrossDispatcher&);

}  // namespace impl
}  // namespace n2io
