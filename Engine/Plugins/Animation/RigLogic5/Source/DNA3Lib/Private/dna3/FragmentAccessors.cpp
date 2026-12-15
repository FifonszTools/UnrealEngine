// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Fragment.h"

#include "dna3/FragmentImpl.h"
#include "dna3/Views.h"
#include "dna3/views/AnimatedMapMappings.h"
#include "dna3/views/AnimatedMaps.h"
#include "dna3/views/BlendShapeChannels.h"
#include "dna3/views/DeltaBlocks.h"
#include "dna3/views/DeltaGroups.h"
#include "dna3/views/Descriptor.h"
#include "dna3/views/Expressions.h"
#include "dna3/views/GUIControls.h"
#include "dna3/views/GUIToRawMappings.h"
#include "dna3/views/GUIs.h"
#include "dna3/views/Joints.h"
#include "dna3/views/PSDDefinitions.h"
#include "dna3/views/RawControls.h"
#include "dna3/views/SplitJoints.h"

#include <cstdint>

namespace dna3 {

Descriptor<ReadWrite> Fragment::descriptor() {
    return Descriptor<ReadWrite>{pImpl->image()};
}

Descriptor<ReadOnly> Fragment::descriptor() const {
    return Descriptor<ReadOnly>{pImpl->image()};
}

Joints<ReadWrite> Fragment::joints(std::uint32_t unitId) {
    return Joints<ReadWrite>{pImpl->image(), unitId};
}

Joints<ReadOnly> Fragment::joints(std::uint32_t unitId) const {
    return Joints<ReadOnly>{pImpl->image(), unitId};
}

RawControls<ReadWrite> Fragment::rawControls(std::uint32_t unitId) {
    return RawControls<ReadWrite>{pImpl->image(), unitId};
}

RawControls<ReadOnly> Fragment::rawControls(std::uint32_t unitId) const {
    return RawControls<ReadOnly>{pImpl->image(), unitId};
}

GUIControls<ReadWrite> Fragment::guiControls(std::uint32_t unitId) {
    return GUIControls<ReadWrite>{pImpl->image(), unitId};
}

GUIControls<ReadOnly> Fragment::guiControls(std::uint32_t unitId) const {
    return GUIControls<ReadOnly>{pImpl->image(), unitId};
}

GUIs<ReadWrite> Fragment::guis() {
    return GUIs<ReadWrite>{pImpl->image()};
}

GUIs<ReadOnly> Fragment::guis() const {
    return GUIs<ReadOnly>{pImpl->image()};
}

GUIToRawMappings<ReadWrite> Fragment::guiToRawMappings(std::uint32_t unitId) {
    return GUIToRawMappings<ReadWrite>{pImpl->image(), unitId};
}

GUIToRawMappings<ReadOnly> Fragment::guiToRawMappings(std::uint32_t unitId) const {
    return GUIToRawMappings<ReadOnly>{pImpl->image(), unitId};
}

BlendShapeChannels<ReadWrite> Fragment::blendShapeChannels(std::uint32_t unitId) {
    return BlendShapeChannels<ReadWrite>{pImpl->image(), unitId};
}

BlendShapeChannels<ReadOnly> Fragment::blendShapeChannels(std::uint32_t unitId) const {
    return BlendShapeChannels<ReadOnly>{pImpl->image(), unitId};
}

MeshBlendShapeChannelMappings<ReadWrite> Fragment::meshBlendShapeChannelMappings(std::uint32_t unitId) {
    return MeshBlendShapeChannelMappings<ReadWrite>{pImpl->image(), unitId};
}

MeshBlendShapeChannelMappings<ReadOnly> Fragment::meshBlendShapeChannelMappings(std::uint32_t unitId) const {
    return MeshBlendShapeChannelMappings<ReadOnly>{pImpl->image(), unitId};
}

AnimatedMaps<ReadWrite> Fragment::animatedMaps(std::uint32_t unitId) {
    return AnimatedMaps<ReadWrite>{pImpl->image(), unitId};
}

AnimatedMaps<ReadOnly> Fragment::animatedMaps(std::uint32_t unitId) const {
    return AnimatedMaps<ReadOnly>{pImpl->image(), unitId};
}

AnimatedMapMappings<ReadWrite> Fragment::animatedMapMappings(std::uint32_t unitId) {
    return AnimatedMapMappings<ReadWrite>{pImpl->image(), unitId};
}

AnimatedMapMappings<ReadOnly> Fragment::animatedMapMappings(std::uint32_t unitId) const {
    return AnimatedMapMappings<ReadOnly>{pImpl->image(), unitId};
}

Expressions<ReadWrite> Fragment::expressions() {
    return Expressions<ReadWrite>{pImpl->image()};
}

Expressions<ReadOnly> Fragment::expressions() const {
    return Expressions<ReadOnly>{pImpl->image()};
}

ExpressionPhases<ReadWrite> Fragment::expressionPhases() {
    return ExpressionPhases<ReadWrite>{pImpl->image()};
}

ExpressionPhases<ReadOnly> Fragment::expressionPhases() const {
    return ExpressionPhases<ReadOnly>{pImpl->image()};
}

SplitJoints<ReadWrite> Fragment::splitJoints() {
    return SplitJoints<ReadWrite>{pImpl->image()};
}

SplitJoints<ReadOnly> Fragment::splitJoints() const {
    return SplitJoints<ReadOnly>{pImpl->image()};
}

PSDDefinitions<ReadWrite> Fragment::psdDefinitions() {
    return PSDDefinitions<ReadWrite>{pImpl->image()};
}

PSDDefinitions<ReadOnly> Fragment::psdDefinitions() const {
    return PSDDefinitions<ReadOnly>{pImpl->image()};
}

PSDControls<ReadWrite> Fragment::psdControls(std::uint32_t unitId) {
    return PSDControls<ReadWrite>{pImpl->image(), unitId};
}

PSDControls<ReadOnly> Fragment::psdControls(std::uint32_t unitId) const {
    return PSDControls<ReadOnly>{pImpl->image(), unitId};
}

DeltaGroups<ReadWrite> Fragment::deltaGroups() {
    return DeltaGroups<ReadWrite>{pImpl->image()};
}

DeltaGroups<ReadOnly> Fragment::deltaGroups() const {
    return DeltaGroups<ReadOnly>{pImpl->image()};
}

DeltaBlocks<ReadWrite> Fragment::deltaBlocks(std::uint32_t unitId) {
    return DeltaBlocks<ReadWrite>{pImpl->image(), unitId};
}

DeltaBlocks<ReadOnly> Fragment::deltaBlocks(std::uint32_t unitId) const {
    return DeltaBlocks<ReadOnly>{pImpl->image(), unitId};
}

Meshes<ReadWrite> Fragment::meshes(std::uint32_t unitId) {
    return Meshes<ReadWrite>{pImpl->image(), unitId};
}

Meshes<ReadOnly> Fragment::meshes(std::uint32_t unitId) const {
    return Meshes<ReadOnly>{pImpl->image(), unitId};
}

MeshGeometries<ReadWrite> Fragment::meshGeometries(std::uint32_t unitId) {
    return MeshGeometries<ReadWrite>{pImpl->image(), unitId};
}

MeshGeometries<ReadOnly> Fragment::meshGeometries(std::uint32_t unitId) const {
    return MeshGeometries<ReadOnly>{pImpl->image(), unitId};
}

MeshSkins<ReadWrite> Fragment::meshSkins(std::uint32_t unitId) {
    return MeshSkins<ReadWrite>{pImpl->image(), unitId};
}

MeshSkins<ReadOnly> Fragment::meshSkins(std::uint32_t unitId) const {
    return MeshSkins<ReadOnly>{pImpl->image(), unitId};
}

BlendShapeTargets<ReadWrite> Fragment::blendShapeTargets(std::uint32_t unitId) {
    return BlendShapeTargets<ReadWrite>{pImpl->image(), unitId};
}

BlendShapeTargets<ReadOnly> Fragment::blendShapeTargets(std::uint32_t unitId) const {
    return BlendShapeTargets<ReadOnly>{pImpl->image(), unitId};
}

JointVisualMetadata<ReadWrite> Fragment::jointVisualMetadata(std::uint32_t unitId) {
    return JointVisualMetadata<ReadWrite>{pImpl->image(), unitId};
}

JointVisualMetadata<ReadOnly> Fragment::jointVisualMetadata(std::uint32_t unitId) const {
    return JointVisualMetadata<ReadOnly>{pImpl->image(), unitId};
}

JointSymmetries<ReadWrite> Fragment::jointSymmetries(std::uint32_t unitId) {
    return JointSymmetries<ReadWrite>{pImpl->image(), unitId};
}

JointSymmetries<ReadOnly> Fragment::jointSymmetries(std::uint32_t unitId) const {
    return JointSymmetries<ReadOnly>{pImpl->image(), unitId};
}

ExpressionPhaseMeshDeformations<ReadWrite> Fragment::expressionPhaseMeshDeformations(std::uint32_t unitId) {
    return ExpressionPhaseMeshDeformations<ReadWrite>{pImpl->image(), unitId};
}

ExpressionPhaseMeshDeformations<ReadOnly> Fragment::expressionPhaseMeshDeformations(std::uint32_t unitId) const {
    return ExpressionPhaseMeshDeformations<ReadOnly>{pImpl->image(), unitId};
}

MeshSymmetries<ReadWrite> Fragment::meshSymmetries(std::uint32_t unitId) {
    return MeshSymmetries<ReadWrite>{pImpl->image(), unitId};
}

MeshSymmetries<ReadOnly> Fragment::meshSymmetries(std::uint32_t unitId) const {
    return MeshSymmetries<ReadOnly>{pImpl->image(), unitId};
}

SplitMaps<ReadWrite> Fragment::splitMaps() {
    return SplitMaps<ReadWrite>{pImpl->image()};
}

SplitMaps<ReadOnly> Fragment::splitMaps() const {
    return SplitMaps<ReadOnly>{pImpl->image()};
}

SplitMapMasks<ReadWrite> Fragment::splitMapMasks(std::uint32_t unitId) {
    return SplitMapMasks<ReadWrite>{pImpl->image(), unitId};
}

SplitMapMasks<ReadOnly> Fragment::splitMapMasks(std::uint32_t unitId) const {
    return SplitMapMasks<ReadOnly>{pImpl->image(), unitId};
}

TextureMapTypes<ReadWrite> Fragment::textureMapTypes() {
    return TextureMapTypes<ReadWrite>{pImpl->image()};
}

TextureMapTypes<ReadOnly> Fragment::textureMapTypes() const {
    return TextureMapTypes<ReadOnly>{pImpl->image()};
}

TextureMaps<ReadWrite> Fragment::textureMaps() {
    return TextureMaps<ReadWrite>{pImpl->image()};
}

TextureMaps<ReadOnly> Fragment::textureMaps() const {
    return TextureMaps<ReadOnly>{pImpl->image()};
}

TextureMasks<ReadWrite> Fragment::textureMasks() {
    return TextureMasks<ReadWrite>{pImpl->image()};
}

TextureMasks<ReadOnly> Fragment::textureMasks() const {
    return TextureMasks<ReadOnly>{pImpl->image()};
}

Shaders<ReadWrite> Fragment::shaders() {
    return Shaders<ReadWrite>{pImpl->image()};
}

Shaders<ReadOnly> Fragment::shaders() const {
    return Shaders<ReadOnly>{pImpl->image()};
}

UVSets<ReadWrite> Fragment::uvSets() {
    return UVSets<ReadWrite>{pImpl->image()};
}

UVSets<ReadOnly> Fragment::uvSets() const {
    return UVSets<ReadOnly>{pImpl->image()};
}

Parts<ReadWrite> Fragment::parts() {
    return Parts<ReadWrite>{pImpl->image()};
}

Parts<ReadOnly> Fragment::parts() const {
    return Parts<ReadOnly>{pImpl->image()};
}

PartMembers<ReadWrite> Fragment::partMembers() {
    return PartMembers<ReadWrite>{pImpl->image()};
}

PartMembers<ReadOnly> Fragment::partMembers() const {
    return PartMembers<ReadOnly>{pImpl->image()};
}

PartMemberRoles<ReadWrite> Fragment::partMemberRoles() {
    return PartMemberRoles<ReadWrite>{pImpl->image()};
}

PartMemberRoles<ReadOnly> Fragment::partMemberRoles() const {
    return PartMemberRoles<ReadOnly>{pImpl->image()};
}

Compositions<ReadWrite> Fragment::compositions() {
    return Compositions<ReadWrite>{pImpl->image()};
}

Compositions<ReadOnly> Fragment::compositions() const {
    return Compositions<ReadOnly>{pImpl->image()};
}

ExternalObjects<ReadWrite> Fragment::externalObjects() {
    return ExternalObjects<ReadWrite>{pImpl->image()};
}

ExternalObjects<ReadOnly> Fragment::externalObjects() const {
    return ExternalObjects<ReadOnly>{pImpl->image()};
}

Vocabularies<ReadWrite> Fragment::vocabularies() {
    return Vocabularies<ReadWrite>{pImpl->image()};
}

Vocabularies<ReadOnly> Fragment::vocabularies() const {
    return Vocabularies<ReadOnly>{pImpl->image()};
}

PartTypes<ReadWrite> Fragment::partTypes() {
    return PartTypes<ReadWrite>{pImpl->image()};
}

PartTypes<ReadOnly> Fragment::partTypes() const {
    return PartTypes<ReadOnly>{pImpl->image()};
}

PartRoles<ReadWrite> Fragment::partRoles() {
    return PartRoles<ReadWrite>{pImpl->image()};
}

PartRoles<ReadOnly> Fragment::partRoles() const {
    return PartRoles<ReadOnly>{pImpl->image()};
}

MeshShaderAssignments<ReadWrite> Fragment::meshShaderAssignments(std::uint32_t unitId) {
    return MeshShaderAssignments<ReadWrite>{pImpl->image(), unitId};
}

MeshShaderAssignments<ReadOnly> Fragment::meshShaderAssignments(std::uint32_t unitId) const {
    return MeshShaderAssignments<ReadOnly>{pImpl->image(), unitId};
}

Twists<ReadWrite> Fragment::twists(std::uint32_t unitId) {
    return Twists<ReadWrite>{pImpl->image(), unitId};
}

Twists<ReadOnly> Fragment::twists(std::uint32_t unitId) const {
    return Twists<ReadOnly>{pImpl->image(), unitId};
}

Swings<ReadWrite> Fragment::swings(std::uint32_t unitId) {
    return Swings<ReadWrite>{pImpl->image(), unitId};
}

Swings<ReadOnly> Fragment::swings(std::uint32_t unitId) const {
    return Swings<ReadOnly>{pImpl->image(), unitId};
}

TransformConstraints<ReadWrite> Fragment::transformConstraints(std::uint32_t unitId) {
    return TransformConstraints<ReadWrite>{pImpl->image(), unitId};
}

TransformConstraints<ReadOnly> Fragment::transformConstraints(std::uint32_t unitId) const {
    return TransformConstraints<ReadOnly>{pImpl->image(), unitId};
}

DirectionConstraints<ReadWrite> Fragment::directionConstraints(std::uint32_t unitId) {
    return DirectionConstraints<ReadWrite>{pImpl->image(), unitId};
}

DirectionConstraints<ReadOnly> Fragment::directionConstraints(std::uint32_t unitId) const {
    return DirectionConstraints<ReadOnly>{pImpl->image(), unitId};
}

RBFSolvers<ReadWrite> Fragment::rbfSolvers(std::uint32_t unitId) {
    return RBFSolvers<ReadWrite>{pImpl->image(), unitId};
}

RBFSolvers<ReadOnly> Fragment::rbfSolvers(std::uint32_t unitId) const {
    return RBFSolvers<ReadOnly>{pImpl->image(), unitId};
}

RBFPoses<ReadWrite> Fragment::rbfPoses(std::uint32_t unitId) {
    return RBFPoses<ReadWrite>{pImpl->image(), unitId};
}

RBFPoses<ReadOnly> Fragment::rbfPoses(std::uint32_t unitId) const {
    return RBFPoses<ReadOnly>{pImpl->image(), unitId};
}

RBFControls<ReadWrite> Fragment::rbfControls(std::uint32_t unitId) {
    return RBFControls<ReadWrite>{pImpl->image(), unitId};
}

RBFControls<ReadOnly> Fragment::rbfControls(std::uint32_t unitId) const {
    return RBFControls<ReadOnly>{pImpl->image(), unitId};
}

MLControls<ReadWrite> Fragment::mlControls(std::uint32_t unitId) {
    return MLControls<ReadWrite>{pImpl->image(), unitId};
}

MLControls<ReadOnly> Fragment::mlControls(std::uint32_t unitId) const {
    return MLControls<ReadOnly>{pImpl->image(), unitId};
}

ExtensionControls<ReadWrite> Fragment::extensionControls(std::uint32_t unitId) {
    return ExtensionControls<ReadWrite>{pImpl->image(), unitId};
}

ExtensionControls<ReadOnly> Fragment::extensionControls(std::uint32_t unitId) const {
    return ExtensionControls<ReadOnly>{pImpl->image(), unitId};
}

MLNetworks<ReadWrite> Fragment::mlNetworks(std::uint32_t unitId) {
    return MLNetworks<ReadWrite>{pImpl->image(), unitId};
}

MLNetworks<ReadOnly> Fragment::mlNetworks(std::uint32_t unitId) const {
    return MLNetworks<ReadOnly>{pImpl->image(), unitId};
}

MLGathers<ReadWrite> Fragment::mlGathers(std::uint32_t unitId) {
    return MLGathers<ReadWrite>{pImpl->image(), unitId};
}

MLGathers<ReadOnly> Fragment::mlGathers(std::uint32_t unitId) const {
    return MLGathers<ReadOnly>{pImpl->image(), unitId};
}

MLWeightedSums<ReadWrite> Fragment::mlWeightedSums(std::uint32_t unitId) {
    return MLWeightedSums<ReadWrite>{pImpl->image(), unitId};
}

MLWeightedSums<ReadOnly> Fragment::mlWeightedSums(std::uint32_t unitId) const {
    return MLWeightedSums<ReadOnly>{pImpl->image(), unitId};
}

MLControlScatters<ReadWrite> Fragment::mlControlScatters(std::uint32_t unitId) {
    return MLControlScatters<ReadWrite>{pImpl->image(), unitId};
}

MLControlScatters<ReadOnly> Fragment::mlControlScatters(std::uint32_t unitId) const {
    return MLControlScatters<ReadOnly>{pImpl->image(), unitId};
}

MLTransformScatters<ReadWrite> Fragment::mlTransformScatters(std::uint32_t unitId) {
    return MLTransformScatters<ReadWrite>{pImpl->image(), unitId};
}

MLTransformScatters<ReadOnly> Fragment::mlTransformScatters(std::uint32_t unitId) const {
    return MLTransformScatters<ReadOnly>{pImpl->image(), unitId};
}

MLGraphs<ReadWrite> Fragment::mlGraphs() {
    return MLGraphs<ReadWrite>{pImpl->image()};
}

MLGraphs<ReadOnly> Fragment::mlGraphs() const {
    return MLGraphs<ReadOnly>{pImpl->image()};
}

MLOperations<ReadWrite> Fragment::mlOperations(std::uint32_t unitId) {
    return MLOperations<ReadWrite>{pImpl->image(), unitId};
}

MLOperations<ReadOnly> Fragment::mlOperations(std::uint32_t unitId) const {
    return MLOperations<ReadOnly>{pImpl->image(), unitId};
}

MeshRegions<ReadWrite> Fragment::meshRegions(std::uint32_t unitId) {
    return MeshRegions<ReadWrite>{pImpl->image(), unitId};
}

MeshRegions<ReadOnly> Fragment::meshRegions(std::uint32_t unitId) const {
    return MeshRegions<ReadOnly>{pImpl->image(), unitId};
}

MixRegions<ReadWrite> Fragment::mixRegions(std::uint32_t unitId) {
    return MixRegions<ReadWrite>{pImpl->image(), unitId};
}

MixRegions<ReadOnly> Fragment::mixRegions(std::uint32_t unitId) const {
    return MixRegions<ReadOnly>{pImpl->image(), unitId};
}

MixRegionSets<ReadWrite> Fragment::mixRegionSets() {
    return MixRegionSets<ReadWrite>{pImpl->image()};
}

MixRegionSets<ReadOnly> Fragment::mixRegionSets() const {
    return MixRegionSets<ReadOnly>{pImpl->image()};
}

SkinTransfers<ReadWrite> Fragment::skinTransfers(std::uint32_t unitId) {
    return SkinTransfers<ReadWrite>{pImpl->image(), unitId};
}

SkinTransfers<ReadOnly> Fragment::skinTransfers(std::uint32_t unitId) const {
    return SkinTransfers<ReadOnly>{pImpl->image(), unitId};
}

}  // namespace dna3
