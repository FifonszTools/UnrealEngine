// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Defs.h"
#include "dna3/Schema.h"
#include "dna3/SchemaDeclaration.h"

#include "n2io/Resize.h"

namespace n2io {
namespace impl {

template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MeshIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MeshGeometryUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MeshSkinUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::BlendShapeTargetsUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::JointVisualMetadataUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::JointSymmetryUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MeshSymmetryUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::TextureMapTypeIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::TextureMapIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::TextureMaskIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::ShaderIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MeshShaderAssignmentUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MeshRegionIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MeshIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MeshGeometryUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MeshSkinUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::BlendShapeTargetsUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::JointVisualMetadataUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::JointSymmetryUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MeshSymmetryUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::TextureMapTypeIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::TextureMapIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::TextureMaskIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::ShaderIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MeshShaderAssignmentUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MeshRegionIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MeshIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MeshIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MeshGeometryUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MeshGeometryUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MeshSkinUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MeshSkinUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::BlendShapeTargetsUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::BlendShapeTargetsUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::JointVisualMetadataUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::JointVisualMetadataUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::JointSymmetryUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::JointSymmetryUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MeshSymmetryUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MeshSymmetryUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::TextureMapTypeIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::TextureMapTypeIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::TextureMapIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::TextureMapIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::TextureMaskIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::TextureMaskIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::ShaderIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::ShaderIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MeshShaderAssignmentUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MeshShaderAssignmentUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MeshRegionIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MeshRegionIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MeshIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MeshIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MeshGeometryUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MeshGeometryUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MeshSkinUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MeshSkinUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::BlendShapeTargetsUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::BlendShapeTargetsUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::JointVisualMetadataUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::JointVisualMetadataUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::JointSymmetryUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::JointSymmetryUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MeshSymmetryUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MeshSymmetryUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::TextureMapTypeIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::TextureMapTypeIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::TextureMapIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::TextureMapIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::TextureMaskIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::TextureMaskIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::ShaderIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::ShaderIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MeshShaderAssignmentUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MeshShaderAssignmentUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MeshRegionIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MeshRegionIdTableUnit>(UnitCopyAcrossDispatcher&);

}  // namespace impl
}  // namespace n2io
