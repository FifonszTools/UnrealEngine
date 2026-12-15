// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// dna3::format::DNASchema declared, not defined, with the `extern template`
// declarations of the n2io engines over it and of the per-unit bodies, so no
// includer emits its own copy; naming the schema here builds none of its
// ImageSchema.

#include "dna3/Defs.h"
#include "dna3/Schema.h"

#include "n2io/Compact.h"
#include "n2io/Convert.h"
#include "n2io/Insert.h"
#include "n2io/Remap.h"
#include "n2io/Resize.h"
#include "n2io/Validation.h"

#include <pma/PolyAllocator.h>

#include <cstddef>

namespace dna3 {
namespace format {

struct DNASchema;

}  // namespace format
}  // namespace dna3

namespace n2io {

extern template DNA3API_TEMPLATE_DECL OperationResult
resize<dna3::format::DNASchema>(ResidentImage*, AbsOffType, const LengthType*, LengthType, Propagation);
extern template DNA3API_TEMPLATE_DECL OperationResult
insert<dna3::format::DNASchema>(ResidentImage*, AbsOffType, LengthType, LengthType, Propagation);
extern template DNA3API_TEMPLATE_DECL OperationResult
remove<dna3::format::DNASchema>(ResidentImage*, AbsOffType, LengthType, LengthType, Propagation);
extern template DNA3API_TEMPLATE_DECL OperationResult
move<dna3::format::DNASchema>(ResidentImage*, AbsOffType, LengthType, AbsOffType, LengthType, LengthType, Propagation);
extern template DNA3API_TEMPLATE_DECL OperationResult
copy<dna3::format::DNASchema>(ResidentImage*, AbsOffType, LengthType, AbsOffType, LengthType, LengthType, Propagation);
extern template DNA3API_TEMPLATE_DECL LengthType sortUnitKeys<dna3::format::DNASchema>(UnitKey*, LengthType);
extern template DNA3API_TEMPLATE_DECL UnitInsertStatus insert<dna3::format::DNASchema>(ResidentImage*,
                                                                                       const UnitKey*,
                                                                                       LengthType);
extern template DNA3API_TEMPLATE_DECL UnitInsertStatus insert<dna3::format::DNASchema>(ResidentImage*,
                                                                                       UnitType,
                                                                                       UnitId,
                                                                                       VersionType);
extern template DNA3API_TEMPLATE_DECL OperationResult allocate<dna3::format::DNASchema>(ResidentImage*, AbsOffType, SizeType);
extern template DNA3API_TEMPLATE_DECL OperationResult deallocate<dna3::format::DNASchema>(ResidentImage*, AbsOffType);
extern template DNA3API_TEMPLATE_DECL ConvertResult convert<dna3::format::DNASchema>(ResidentImage*, VersionType);
extern template DNA3API_TEMPLATE_DECL CompactResult
compact<dna3::format::DNASchema, pma::PolyAllocator<char>>(ResidentImage*, const pma::PolyAllocator<char>&);
extern template DNA3API_TEMPLATE_DECL bool hasNonZeroPadding<dna3::format::DNASchema>(const ResidentImage*);
extern template DNA3API_TEMPLATE_DECL RemapResult
remap<dna3::format::DNASchema, pma::PolyAllocator<char>>(ResidentImage*,
                                                         DatabaseId,
                                                         AssetId,
                                                         FragmentId,
                                                         DatabaseId,
                                                         AssetId,
                                                         FragmentId,
                                                         const pma::PolyAllocator<char>&);
extern template DNA3API_TEMPLATE_DECL RemapResult
remap<dna3::format::DNASchema, pma::PolyAllocator<char>>(ResidentImage*,
                                                         DatabaseId,
                                                         AssetId,
                                                         FragmentId,
                                                         const pma::PolyAllocator<char>&);

namespace impl {
extern template DNA3API_TEMPLATE_DECL CleanResult
clean<dna3::format::DNASchema, pma::PolyAllocator<char>>(ResidentImage*, const pma::PolyAllocator<char>&);
extern template DNA3API_TEMPLATE_DECL CleanResult
clean<dna3::format::DNASchema, dna3::format::ImageAllocator>(ResidentImage*, const dna3::format::ImageAllocator&);

// The per-unit bodies behind resize / insert / remove / move / copy, one set
// per DNASchema unit in declaration order, defined per unit family in
// src/dna3/SchemaInstantiations{Behavior,Expressions,Geometry,Solvers}.cpp so
// no object file carries the whole schema. A schema extending DNASchema
// instantiates only its own units' bodies.
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::FragmentMetadataUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::FragmentMetadataUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::FragmentMetadataUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::FragmentMetadataUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::FragmentMetadataUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::FragmentMetadataUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::DescriptorUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::DescriptorUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::DescriptorUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::DescriptorUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::DescriptorUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::DescriptorUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::JointIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::JointIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::JointIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::JointIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::JointIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::JointIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::DeltaBlockUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::DeltaBlockUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::DeltaBlockUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::DeltaBlockUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::DeltaBlockUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::DeltaBlockUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::RawControlIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::RawControlIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::RawControlIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::RawControlIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::RawControlIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::RawControlIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::GUIControlIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::GUIControlIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::GUIControlIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::GUIControlIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::GUIControlIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::GUIControlIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::GUIIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::GUIIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::GUIIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::GUIIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::GUIIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::GUIIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::BlendShapeChannelIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::BlendShapeChannelIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::BlendShapeChannelIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::BlendShapeChannelIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::BlendShapeChannelIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::BlendShapeChannelIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MeshBlendShapeChannelMappingUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MeshBlendShapeChannelMappingUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MeshBlendShapeChannelMappingUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MeshBlendShapeChannelMappingUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MeshBlendShapeChannelMappingUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MeshBlendShapeChannelMappingUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::AnimatedMapIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::AnimatedMapIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::AnimatedMapIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::AnimatedMapIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::AnimatedMapIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::AnimatedMapIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::AnimatedMapMappingUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::AnimatedMapMappingUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::AnimatedMapMappingUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::AnimatedMapMappingUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::AnimatedMapMappingUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::AnimatedMapMappingUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::ExpressionIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::ExpressionIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::ExpressionIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::ExpressionIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::ExpressionIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::ExpressionIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::SplitJointIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::SplitJointIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::SplitJointIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::SplitJointIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::SplitJointIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::SplitJointIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::PSDControlIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::PSDControlIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::PSDControlIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::PSDControlIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::PSDControlIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::PSDControlIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::PSDDefinitionIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::PSDDefinitionIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::PSDDefinitionIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::PSDDefinitionIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::PSDDefinitionIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::PSDDefinitionIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MeshIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MeshIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MeshIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MeshIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MeshIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MeshIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MeshGeometryUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MeshGeometryUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MeshGeometryUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MeshGeometryUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MeshGeometryUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MeshGeometryUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MeshSkinUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MeshSkinUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MeshSkinUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MeshSkinUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MeshSkinUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MeshSkinUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::BlendShapeTargetsUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::BlendShapeTargetsUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::BlendShapeTargetsUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::BlendShapeTargetsUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::BlendShapeTargetsUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::BlendShapeTargetsUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::JointVisualMetadataUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::JointVisualMetadataUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::JointVisualMetadataUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::JointVisualMetadataUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::JointVisualMetadataUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::JointVisualMetadataUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::JointSymmetryUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::JointSymmetryUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::JointSymmetryUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::JointSymmetryUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::JointSymmetryUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::JointSymmetryUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::ExpressionPhaseMeshDeformationUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::ExpressionPhaseMeshDeformationUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::ExpressionPhaseMeshDeformationUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::ExpressionPhaseMeshDeformationUnit>(
    UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::ExpressionPhaseMeshDeformationUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::ExpressionPhaseMeshDeformationUnit>(
    UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MeshSymmetryUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MeshSymmetryUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MeshSymmetryUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MeshSymmetryUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MeshSymmetryUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MeshSymmetryUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::SplitMapIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::SplitMapIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::SplitMapIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::SplitMapIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::SplitMapIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::SplitMapIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::SplitMapMaskUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::SplitMapMaskUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::SplitMapMaskUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::SplitMapMaskUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::SplitMapMaskUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::SplitMapMaskUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::TextureMapTypeIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::TextureMapTypeIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::TextureMapTypeIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::TextureMapTypeIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::TextureMapTypeIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::TextureMapTypeIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::TextureMapIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::TextureMapIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::TextureMapIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::TextureMapIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::TextureMapIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::TextureMapIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::TextureMaskIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::TextureMaskIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::TextureMaskIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::TextureMaskIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::TextureMaskIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::TextureMaskIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::ShaderIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::ShaderIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::ShaderIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::ShaderIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::ShaderIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::ShaderIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MeshShaderAssignmentUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MeshShaderAssignmentUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MeshShaderAssignmentUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MeshShaderAssignmentUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MeshShaderAssignmentUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MeshShaderAssignmentUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::TwistIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::TwistIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::TwistIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::TwistIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::TwistIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::TwistIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::SwingIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::SwingIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::SwingIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::SwingIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::SwingIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::SwingIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::TransformConstraintIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::TransformConstraintIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::TransformConstraintIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::TransformConstraintIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::TransformConstraintIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::TransformConstraintIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::DirectionConstraintIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::DirectionConstraintIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::DirectionConstraintIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::DirectionConstraintIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::DirectionConstraintIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::DirectionConstraintIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::ExternalObjectIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::ExternalObjectIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::ExternalObjectIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::ExternalObjectIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::ExternalObjectIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::ExternalObjectIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::VocabularyIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::VocabularyIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::VocabularyIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::VocabularyIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::VocabularyIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::VocabularyIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::PartTypeIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::PartTypeIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::PartTypeIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::PartTypeIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::PartTypeIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::PartTypeIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::PartRoleIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::PartRoleIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::PartRoleIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::PartRoleIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::PartRoleIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::PartRoleIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::GUIToRawMappingUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::GUIToRawMappingUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::GUIToRawMappingUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::GUIToRawMappingUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::GUIToRawMappingUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::GUIToRawMappingUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::RBFControlIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::RBFControlIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::RBFControlIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::RBFControlIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::RBFControlIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::RBFControlIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::RBFPoseIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::RBFPoseIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::RBFPoseIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::RBFPoseIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::RBFPoseIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::RBFPoseIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::RBFSolverIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::RBFSolverIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::RBFSolverIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::RBFSolverIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::RBFSolverIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::RBFSolverIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MLControlIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MLControlIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MLControlIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MLControlIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MLControlIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MLControlIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MLNetworkUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MLNetworkUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MLNetworkUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MLNetworkUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MLNetworkUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MLNetworkUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MLGatherUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MLGatherUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MLGatherUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MLGatherUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MLGatherUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MLGatherUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MLWeightedSumUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MLWeightedSumUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MLWeightedSumUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MLWeightedSumUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MLWeightedSumUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MLWeightedSumUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MLControlScatterUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MLControlScatterUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MLControlScatterUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MLControlScatterUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MLControlScatterUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MLControlScatterUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MeshRegionIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MeshRegionIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MeshRegionIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MeshRegionIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MeshRegionIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MeshRegionIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MLGraphIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MLGraphIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MLGraphIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MLGraphIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MLGraphIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MLGraphIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MixRegionIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MixRegionIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MixRegionIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MixRegionIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MixRegionIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MixRegionIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::SkinTransferUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::SkinTransferUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::SkinTransferUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::SkinTransferUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::SkinTransferUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::SkinTransferUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MixRegionSetIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MixRegionSetIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MixRegionSetIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MixRegionSetIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MixRegionSetIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MixRegionSetIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MLOperationIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MLOperationIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MLOperationIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MLOperationIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MLOperationIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MLOperationIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::ExpressionPhaseIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::ExpressionPhaseIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::ExpressionPhaseIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::ExpressionPhaseIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::ExpressionPhaseIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::ExpressionPhaseIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::ExtensionControlIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::ExtensionControlIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::ExtensionControlIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::ExtensionControlIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::ExtensionControlIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::ExtensionControlIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::MLTransformScatterUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::MLTransformScatterUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::MLTransformScatterUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::MLTransformScatterUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::MLTransformScatterUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::MLTransformScatterUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::UVSetIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::UVSetIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::UVSetIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::UVSetIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::UVSetIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::UVSetIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::PartIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::PartIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::PartIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::PartIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::PartIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::PartIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::PartMembersUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::PartMembersUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::PartMembersUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::PartMembersUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::PartMembersUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::PartMembersUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::PartMemberRolesUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::PartMemberRolesUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::PartMemberRolesUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::PartMemberRolesUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::PartMemberRolesUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::PartMemberRolesUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::CompositionIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::CompositionIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::CompositionIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::CompositionIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::CompositionIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::CompositionIdTableUnit>(UnitCopyAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void resizeWithin<dna3::format::DeltaGroupIdTableUnit>(UnitResizeDispatcher&);
extern template DNA3API_TEMPLATE_DECL void editWithin<dna3::format::DeltaGroupIdTableUnit>(UnitEditDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveWithin<dna3::format::DeltaGroupIdTableUnit>(UnitMoveDispatcher&);
extern template DNA3API_TEMPLATE_DECL void moveAcross<dna3::format::DeltaGroupIdTableUnit>(UnitMoveAcrossDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyWithin<dna3::format::DeltaGroupIdTableUnit>(UnitCopyDispatcher&);
extern template DNA3API_TEMPLATE_DECL void copyAcross<dna3::format::DeltaGroupIdTableUnit>(UnitCopyAcrossDispatcher&);
}  // namespace impl

namespace validation {
extern template DNA3API_TEMPLATE_DECL bool isValidHeader<dna3::format::DNASchema>(const char*, std::size_t);
extern template DNA3API_TEMPLATE_DECL bool isValidUnitLayout<dna3::format::DNASchema>(const Image*);
extern template DNA3API_TEMPLATE_DECL bool isValidUnitLayout<dna3::format::DNASchema>(const Image*, EntryScope);
extern template DNA3API_TEMPLATE_DECL bool isValidPadding<dna3::format::DNASchema>(const Image*);
extern template DNA3API_TEMPLATE_DECL bool isValidPadding<dna3::format::DNASchema>(const Image*, EntryScope);
}  // namespace validation

// The Image class templates over DNASchema are declared in the private
// src/dna3/SchemaInstantiations.h: they cannot be exported, so declaring them
// here would hand authors an unlinkable symbol.

}  // namespace n2io
