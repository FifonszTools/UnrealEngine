// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// The definition of dna3::format::DNASchema, for a unit that drives the n2io
// engines over it.

#include "dna3/Fragment.h"
#include "dna3/Schema.h"
#include "dna3/SchemaDeclaration.h"

namespace dna3 {
namespace format {

// DNASchema::fingerprint() covers every unit the base schema declares, at
// every unit version, over the walk dna3::introspect(SchemaVisitor*) hands:
// a declaration, a label, an edge or a change of the walk in N2IO moves it;
// no data does. A host holds it beside bytes it can build again and builds
// them again when it differs; no file DNA3 writes holds it and DNA3 compares
// it nowhere. An attached extension's units are not in it: their value is
// the fingerprint() of the extension's delta schema. A struct, not an
// alias: every template instantiated over the schema is named by
// DNASchema in symbols and debug information, where an alias spells the
// whole unit list.
struct DNASchema : n2io::ImageSchema<n2io::sid4("DNA "),
                                     static_cast<n2io::VersionType>(FileVersion::latest),
                                     FragmentMetadataUnit,
                                     DescriptorUnit,
                                     CompositionIdTableUnit,
                                     JointIdTableUnit,
                                     DeltaBlockUnit,
                                     RawControlIdTableUnit,
                                     GUIControlIdTableUnit,
                                     GUIIdTableUnit,
                                     BlendShapeChannelIdTableUnit,
                                     MeshBlendShapeChannelMappingUnit,
                                     AnimatedMapIdTableUnit,
                                     AnimatedMapMappingUnit,
                                     ExpressionIdTableUnit,
                                     SplitJointIdTableUnit,
                                     PSDControlIdTableUnit,
                                     PSDDefinitionIdTableUnit,
                                     MeshIdTableUnit,
                                     MeshGeometryUnit,
                                     MeshSkinUnit,
                                     BlendShapeTargetsUnit,
                                     JointVisualMetadataUnit,
                                     JointSymmetryUnit,
                                     ExpressionPhaseMeshDeformationUnit,
                                     MeshSymmetryUnit,
                                     SplitMapIdTableUnit,
                                     SplitMapMaskUnit,
                                     TextureMapTypeIdTableUnit,
                                     TextureMapIdTableUnit,
                                     TextureMaskIdTableUnit,
                                     ShaderIdTableUnit,
                                     MeshShaderAssignmentUnit,
                                     TwistIdTableUnit,
                                     SwingIdTableUnit,
                                     RBFControlIdTableUnit,
                                     RBFPoseIdTableUnit,
                                     RBFSolverIdTableUnit,
                                     MLControlIdTableUnit,
                                     MLNetworkUnit,
                                     MLGatherUnit,
                                     MLWeightedSumUnit,
                                     MLControlScatterUnit,
                                     MeshRegionIdTableUnit,
                                     MLGraphIdTableUnit,
                                     MixRegionIdTableUnit,
                                     SkinTransferUnit,
                                     MixRegionSetIdTableUnit,
                                     MLOperationIdTableUnit,
                                     DeltaGroupIdTableUnit,
                                     ExpressionPhaseIdTableUnit,
                                     ExtensionControlIdTableUnit,
                                     MLTransformScatterUnit,
                                     UVSetIdTableUnit,
                                     PartIdTableUnit,
                                     PartMembersUnit,
                                     PartMemberRolesUnit,
                                     TransformConstraintIdTableUnit,
                                     DirectionConstraintIdTableUnit,
                                     ExternalObjectIdTableUnit,
                                     GUIToRawMappingUnit,
                                     VocabularyIdTableUnit,
                                     PartTypeIdTableUnit,
                                     PartRoleIdTableUnit> {};

}  // namespace format
}  // namespace dna3
