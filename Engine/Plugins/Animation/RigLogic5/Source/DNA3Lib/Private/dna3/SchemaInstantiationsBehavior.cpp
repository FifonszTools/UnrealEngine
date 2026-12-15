// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Defs.h"
#include "dna3/Schema.h"
#include "dna3/SchemaDeclaration.h"

#include "n2io/Resize.h"

namespace n2io {
namespace impl {

template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::FragmentMetadataUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::DescriptorUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::JointIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::DeltaBlockUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::RawControlIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::GUIControlIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::ExtensionControlIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::GUIIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::BlendShapeChannelIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::MeshBlendShapeChannelMappingUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::AnimatedMapIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::AnimatedMapMappingUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::PartIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::PartMembersUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::PartMemberRolesUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::CompositionIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::DeltaGroupIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::ExternalObjectIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::VocabularyIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::PartTypeIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::PartRoleIdTableUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void resizeWithin<dna3::format::GUIToRawMappingUnit>(UnitResizeDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::FragmentMetadataUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::DescriptorUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::JointIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::DeltaBlockUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::RawControlIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::GUIControlIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::ExtensionControlIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::GUIIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::BlendShapeChannelIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::MeshBlendShapeChannelMappingUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::AnimatedMapIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::AnimatedMapMappingUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::PartIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::PartMembersUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::PartMemberRolesUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::CompositionIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::DeltaGroupIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::ExternalObjectIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::VocabularyIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::PartTypeIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::PartRoleIdTableUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void editWithin<dna3::format::GUIToRawMappingUnit>(UnitEditDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::FragmentMetadataUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::FragmentMetadataUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::DescriptorUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::DescriptorUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::JointIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::JointIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::DeltaBlockUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::DeltaBlockUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::RawControlIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::RawControlIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::GUIControlIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::GUIControlIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::ExtensionControlIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::ExtensionControlIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::GUIIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::GUIIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::BlendShapeChannelIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::BlendShapeChannelIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::MeshBlendShapeChannelMappingUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::MeshBlendShapeChannelMappingUnit>(
    UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::AnimatedMapIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::AnimatedMapIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::AnimatedMapMappingUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::AnimatedMapMappingUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::PartIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::PartIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::PartMembersUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::PartMembersUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::PartMemberRolesUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::PartMemberRolesUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::CompositionIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::DeltaGroupIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::CompositionIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::DeltaGroupIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::ExternalObjectIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::VocabularyIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::PartTypeIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::PartRoleIdTableUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveWithin<dna3::format::GUIToRawMappingUnit>(UnitMoveDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::ExternalObjectIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::VocabularyIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::PartTypeIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::PartRoleIdTableUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void moveAcross<dna3::format::GUIToRawMappingUnit>(UnitMoveAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::FragmentMetadataUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::FragmentMetadataUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::DescriptorUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::DescriptorUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::JointIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::JointIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::DeltaBlockUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::DeltaBlockUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::RawControlIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::RawControlIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::GUIControlIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::GUIControlIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::ExtensionControlIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::ExtensionControlIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::GUIIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::GUIIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::BlendShapeChannelIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::BlendShapeChannelIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::MeshBlendShapeChannelMappingUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::MeshBlendShapeChannelMappingUnit>(
    UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::AnimatedMapIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::AnimatedMapIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::AnimatedMapMappingUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::AnimatedMapMappingUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::PartIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::PartMembersUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::PartMemberRolesUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::CompositionIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::DeltaGroupIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::PartIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::PartMembersUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::PartMemberRolesUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::CompositionIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::DeltaGroupIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::ExternalObjectIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::VocabularyIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::PartTypeIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::PartRoleIdTableUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyWithin<dna3::format::GUIToRawMappingUnit>(UnitCopyDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::ExternalObjectIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::VocabularyIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::PartTypeIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::PartRoleIdTableUnit>(UnitCopyAcrossDispatcher&);
template DNA3API_TEMPLATE_FUNCTION_DEFN void copyAcross<dna3::format::GUIToRawMappingUnit>(UnitCopyAcrossDispatcher&);

}  // namespace impl
}  // namespace n2io
