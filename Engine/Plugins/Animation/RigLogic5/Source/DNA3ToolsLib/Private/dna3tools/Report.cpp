// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <dna3tools/Report.h>

#include "dna3tools/ReportAccess.h"

#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

#include <n2io/Macros.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

namespace {

struct CodeFacts {
    Report::Type type;
    const char* name;
};

// The one statement of a code's type and spelling.
CodeFacts factsOf(Report::Code code) {
    switch (code) {
    case Report::Code::ScalarMismatch:
        return {Report::Type::Content, "ScalarMismatch"};
    case Report::Code::StringMismatch:
        return {Report::Type::Content, "StringMismatch"};
    case Report::Code::TupleMismatch:
        return {Report::Type::Content, "TupleMismatch"};
    case Report::Code::ArrayMismatch:
        return {Report::Type::Content, "ArrayMismatch"};
    case Report::Code::IndexSetMismatch:
        return {Report::Type::Content, "IndexSetMismatch"};
    case Report::Code::LODPrefixTableMismatch:
        return {Report::Type::Content, "LODPrefixTableMismatch"};
    case Report::Code::MappingMismatch:
        return {Report::Type::Content, "MappingMismatch"};
    case Report::Code::MappingPairsReadOtherwise:
        return {Report::Type::Content, "MappingPairsReadOtherwise"};
    case Report::Code::RecordOnlyInExpected:
        return {Report::Type::Content, "RecordOnlyInExpected"};
    case Report::Code::RecordOnlyInGot:
        return {Report::Type::Content, "RecordOnlyInGot"};
    case Report::Code::IndexRepeatedUnderTwoValues:
        return {Report::Type::Content, "IndexRepeatedUnderTwoValues"};
    case Report::Code::JointListLacksNamedJoint:
        return {Report::Type::Content, "JointListLacksNamedJoint"};
    case Report::Code::MLJointsTypeKeyAddedOtherThanAbsentReading:
        return {Report::Type::Content, "MLJointsTypeKeyAddedOtherThanAbsentReading"};
    case Report::Code::MLJointsConventionCompletedOtherThanRigOwn:
        return {Report::Type::Content, "MLJointsConventionCompletedOtherThanRigOwn"};
    case Report::Code::ListReordered:
        return {Report::Type::Order, "ListReordered"};
    case Report::Code::GUIToRawComponentsInterleavedDifferently:
        return {Report::Type::Order, "GUIToRawComponentsInterleavedDifferently"};
    case Report::Code::FunctionRecordReindexed:
        return {Report::Type::Order, "FunctionRecordReindexed"};
    case Report::Code::NonRigScalarMismatch:
        return {Report::Type::Repr, "NonRigScalarMismatch"};
    case Report::Code::LODPrefixTableZeroPaddingDiffers:
        return {Report::Type::Repr, "LODPrefixTableZeroPaddingDiffers"};
    case Report::Code::MLPRowCountsSpelledDifferently:
        return {Report::Type::Repr, "MLPRowCountsSpelledDifferently"};
    case Report::Code::RotationsEqualWithinTolerance:
        return {Report::Type::Reencoded, "RotationsEqualWithinTolerance"};
    case Report::Code::BlendShapeChannelLODListingNotRoundTripped:
        return {Report::Type::Coverage, "BlendShapeChannelLODListingNotRoundTripped"};
    case Report::Code::MandatoryFieldAbsentInSource:
        return {Report::Type::Repair, "MandatoryFieldAbsentInSource"};
    case Report::Code::JointListIncompleteInSource:
        return {Report::Type::Repair, "JointListIncompleteInSource"};
    case Report::Code::MLJointsConventionIncompleteInSource:
        return {Report::Type::Repair, "MLJointsConventionIncompleteInSource"};
    case Report::Code::JointNeutralsSizedApartFromNames:
        return {Report::Type::Repair, "JointNeutralsSizedApartFromNames"};
    case Report::Code::BlendShapeChannelsListedPastNameTable:
        return {Report::Type::Repair, "BlendShapeChannelsListedPastNameTable"};
    case Report::Code::BlendShapeChannelRowsPastListing:
        return {Report::Type::Repair, "BlendShapeChannelRowsPastListing"};
    case Report::Code::BlendShapeChannelRowsShortOfListing:
        return {Report::Type::Repair, "BlendShapeChannelRowsShortOfListing"};
    case Report::Code::BlendShapeChannelDrivenFromSeveralControls:
        return {Report::Type::Repair, "BlendShapeChannelDrivenFromSeveralControls"};
    case Report::Code::LODPrefixTableWithoutRowsSizedApartFromLODs:
        return {Report::Type::Repair, "LODPrefixTableWithoutRowsSizedApartFromLODs"};
    case Report::Code::MeshSkinInfluencesPastMaximum:
        return {Report::Type::Repair, "MeshSkinInfluencesPastMaximum"};
    case Report::Code::RawControlsFinerThanDrivingGUIControl:
        return {Report::Type::Repair, "RawControlsFinerThanDrivingGUIControl"};
    case Report::Code::PSDControlsReadPastNetListing:
        return {Report::Type::Repair, "PSDControlsReadPastNetListing"};
    case Report::Code::RBFControlWrittenBySeveralSolversUnread:
        return {Report::Type::Repair, "RBFControlWrittenBySeveralSolversUnread"};
    case Report::Code::MLJointsTypeKeysAbsent:
        return {Report::Type::Repair, "MLJointsTypeKeysAbsent"};
    case Report::Code::MLJointsConventionKeysAbsent:
        return {Report::Type::Repair, "MLJointsConventionKeysAbsent"};
    case Report::Code::MLScatterJointListedAtNoLOD:
        return {Report::Type::Repair, "MLScatterJointListedAtNoLOD"};
    case Report::Code::MLOperationListedApartFromReaders:
        return {Report::Type::Repair, "MLOperationListedApartFromReaders"};
    case Report::Code::MLOperationListedWhereUnused:
        return {Report::Type::Repair, "MLOperationListedWhereUnused"};
    case Report::Code::MLGatherListedShortOfNetwork:
        return {Report::Type::Repair, "MLGatherListedShortOfNetwork"};
    case Report::Code::MLScatterListedApartFromNetwork:
        return {Report::Type::Repair, "MLScatterListedApartFromNetwork"};
    case Report::Code::BandsStatedReversed:
        return {Report::Type::Repair, "BandsStatedReversed"};
    case Report::Code::QuaternionFlaggedJointRotationsReencoded:
        return {Report::Type::Loss, "QuaternionFlaggedJointRotationsReencoded"};
    case Report::Code::JointsRehomedToDriverLOD:
        return {Report::Type::Rewrite, "JointsRehomedToDriverLOD"};
    case Report::Code::AnimatedMapsRehomedToMappingLOD:
        return {Report::Type::Rewrite, "AnimatedMapsRehomedToMappingLOD"};
    case Report::Code::RAFVertexTableShortOfMesh:
        return {Report::Type::Rewrite, "RAFVertexTableShortOfMesh"};
    case Report::Code::MeshesOutsideRecordedIndexList:
        return {Report::Type::Loss, "MeshesOutsideRecordedIndexList"};
    case Report::Code::DeltaBlockNamesNoGroup:
        return {Report::Type::Loss, "DeltaBlockNamesNoGroup"};
    case Report::Code::DeltaGroupNamedByTwoBlocks:
        return {Report::Type::Loss, "DeltaGroupNamedByTwoBlocks"};
    case Report::Code::DeltaGroupColumnsExceedJointGroup:
        return {Report::Type::Loss, "DeltaGroupColumnsExceedJointGroup"};
    case Report::Code::DeltaBlockColumnNullOrRepeated:
        return {Report::Type::Loss, "DeltaBlockColumnNullOrRepeated"};
    case Report::Code::DeltaMatrixNotRowsByColumns:
        return {Report::Type::Loss, "DeltaMatrixNotRowsByColumns"};
    case Report::Code::DeltaEulerOffRecordHemisphere:
        return {Report::Type::Loss, "DeltaEulerOffRecordHemisphere"};
    case Report::Code::MeshComponentListsSizedApart:
        return {Report::Type::Loss, "MeshComponentListsSizedApart"};
    case Report::Code::BlendShapeTargetVerticesOutOfOrder:
        return {Report::Type::Loss, "BlendShapeTargetVerticesOutOfOrder"};
    case Report::Code::MeshBlendShapeChannelMappingsNameNoObject:
        return {Report::Type::Loss, "MeshBlendShapeChannelMappingsNameNoObject"};
    case Report::Code::MeshUVSetsBeyondOne:
        return {Report::Type::Loss, "MeshUVSetsBeyondOne"};
    case Report::Code::MeshNamedBySeveralRows:
        return {Report::Type::Loss, "MeshNamedBySeveralRows"};
    case Report::Code::LookupSpansPastPool:
        return {Report::Type::Loss, "LookupSpansPastPool"};
    case Report::Code::BlendShapeChannelDriverRepeated:
        return {Report::Type::Loss, "BlendShapeChannelDriverRepeated"};
    case Report::Code::BlendShapeChannelListingIndexesCompanionDNA:
        return {Report::Type::Loss, "BlendShapeChannelListingIndexesCompanionDNA"};
    case Report::Code::BlendShapeChannelListingOtherThanRig:
        return {Report::Type::Loss, "BlendShapeChannelListingOtherThanRig"};
    case Report::Code::BlendShapeChannelsDrivenListedAtNoLOD:
        return {Report::Type::Loss, "BlendShapeChannelsDrivenListedAtNoLOD"};
    case Report::Code::BlendShapeChannelsDrivenFromControlNotInDNA:
        return {Report::Type::Loss, "BlendShapeChannelsDrivenFromControlNotInDNA"};
    case Report::Code::AnimatedMapRecordsNameNoTextureMapOrMask:
        return {Report::Type::Loss, "AnimatedMapRecordsNameNoTextureMapOrMask"};
    case Report::Code::AnimatedMapRecordsNameNoMask:
        return {Report::Type::Loss, "AnimatedMapRecordsNameNoMask"};
    case Report::Code::AnimatedMapRecordsUnactivated:
        return {Report::Type::Loss, "AnimatedMapRecordsUnactivated"};
    case Report::Code::AnimatedMapActivationsRepeated:
        return {Report::Type::Loss, "AnimatedMapActivationsRepeated"};
    case Report::Code::AnimatedMapRecordsRepeatTextureMap:
        return {Report::Type::Loss, "AnimatedMapRecordsRepeatTextureMap"};
    case Report::Code::AnimatedMapActivationsWithoutDrivingControl:
        return {Report::Type::Loss, "AnimatedMapActivationsWithoutDrivingControl"};
    case Report::Code::AnimatedMapChannelListingIndexesCompanionDNA:
        return {Report::Type::Loss, "AnimatedMapChannelListingIndexesCompanionDNA"};
    case Report::Code::AnimatedMapChannelListingByOwnOrder:
        return {Report::Type::Loss, "AnimatedMapChannelListingByOwnOrder"};
    case Report::Code::AnimatedMapChannelsNotInCompanionDNA:
        return {Report::Type::Loss, "AnimatedMapChannelsNotInCompanionDNA"};
    case Report::Code::AnimatedMapMappingsWithoutTextureBinding:
        return {Report::Type::Loss, "AnimatedMapMappingsWithoutTextureBinding"};
    case Report::Code::AnimatedMapMappingsControlDrivesNoPhase:
        return {Report::Type::Loss, "AnimatedMapMappingsControlDrivesNoPhase"};
    case Report::Code::AnimatedMapBandFurtherIntervals:
        return {Report::Type::Loss, "AnimatedMapBandFurtherIntervals"};
    case Report::Code::AnimatedMapBandNotIdentity:
        return {Report::Type::Loss, "AnimatedMapBandNotIdentity"};
    case Report::Code::AnimatedMapMappingsControlNotInDNA:
        return {Report::Type::Loss, "AnimatedMapMappingsControlNotInDNA"};
    case Report::Code::AnimatedMapMappingsMapNotInDNA:
        return {Report::Type::Loss, "AnimatedMapMappingsMapNotInDNA"};
    case Report::Code::GUIToRawOrderAcrossUnits:
        return {Report::Type::Coverage, "GUIToRawOrderAcrossUnits"};
    case Report::Code::PSDRowNamesNoPSDControl:
        return {Report::Type::Loss, "PSDRowNamesNoPSDControl"};
    case Report::Code::PSDRowInputsNameNoControl:
        return {Report::Type::Loss, "PSDRowInputsNameNoControl"};
    case Report::Code::PSDNetOutputNamesNoPhase:
        return {Report::Type::Loss, "PSDNetOutputNamesNoPhase"};
    case Report::Code::PSDNetOutputPhaseDrivenByOtherControl:
        return {Report::Type::Loss, "PSDNetOutputPhaseDrivenByOtherControl"};
    case Report::Code::PSDNetInputsNameUndrivenPhase:
        return {Report::Type::Loss, "PSDNetInputsNameUndrivenPhase"};
    case Report::Code::PSDNetDefinitionOtherThanDerived:
        return {Report::Type::Loss, "PSDNetDefinitionOtherThanDerived"};
    case Report::Code::PSDNetDefinitionUnderived:
        return {Report::Type::Loss, "PSDNetDefinitionUnderived"};
    case Report::Code::PSDDefinitionsAbsent:
        return {Report::Type::Loss, "PSDDefinitionsAbsent"};
    case Report::Code::PSDControlSlotNamesNoControl:
        return {Report::Type::Loss, "PSDControlSlotNamesNoControl"};
    case Report::Code::PSDControlNetLeftOut:
        return {Report::Type::Loss, "PSDControlNetLeftOut"};
    case Report::Code::RBFPoseInputNotRawControl:
        return {Report::Type::Loss, "RBFPoseInputNotRawControl"};
    case Report::Code::RBFPoseOutputDrivesNoExpression:
        return {Report::Type::Loss, "RBFPoseOutputDrivesNoExpression"};
    case Report::Code::RBFSolverNormalizeMethodUnheld:
        return {Report::Type::Loss, "RBFSolverNormalizeMethodUnheld"};
    case Report::Code::RBFSolverAutomaticRadiusModeUnheld:
        return {Report::Type::Loss, "RBFSolverAutomaticRadiusModeUnheld"};
    case Report::Code::RBFSolverAxisUnheld:
        return {Report::Type::Loss, "RBFSolverAxisUnheld"};
    case Report::Code::RBFSolverRadiusUnheld:
        return {Report::Type::Loss, "RBFSolverRadiusUnheld"};
    case Report::Code::RBFSolverWeightThresholdUnheld:
        return {Report::Type::Loss, "RBFSolverWeightThresholdUnheld"};
    case Report::Code::RBFSolverDriverValuesUnheld:
        return {Report::Type::Loss, "RBFSolverDriverValuesUnheld"};
    case Report::Code::MLJointsPairingsPastJoints:
        return {Report::Type::Loss, "MLJointsPairingsPastJoints"};
    case Report::Code::MeshSkinInfluencesPastJoints:
        return {Report::Type::Loss, "MeshSkinInfluencesPastJoints"};
    case Report::Code::MeshBlendShapeTargetsPastChannels:
        return {Report::Type::Loss, "MeshBlendShapeTargetsPastChannels"};
    case Report::Code::SplitMapMasksPastMeshes:
        return {Report::Type::Loss, "SplitMapMasksPastMeshes"};
    case Report::Code::MLJointsPairingsNameUnwrittenInput:
        return {Report::Type::Loss, "MLJointsPairingsNameUnwrittenInput"};
    case Report::Code::MLJointsGroupWrittenBySeveralNetworks:
        return {Report::Type::Loss, "MLJointsGroupWrittenBySeveralNetworks"};
    case Report::Code::MLControlsOutOfScatterOrder:
        return {Report::Type::Loss, "MLControlsOutOfScatterOrder"};
    case Report::Code::MLScatterRowsPerLODStatedOtherwise:
        return {Report::Type::Loss, "MLScatterRowsPerLODStatedOtherwise"};
    case Report::Code::MLScatterNamesSeveralNetworks:
        return {Report::Type::Loss, "MLScatterNamesSeveralNetworks"};
    case Report::Code::MLScatterOutputsPastNetworkWidth:
        return {Report::Type::Loss, "MLScatterOutputsPastNetworkWidth"};
    case Report::Code::MLScatterNetworkNamedRepeatedly:
        return {Report::Type::Loss, "MLScatterNetworkNamedRepeatedly"};
    case Report::Code::MLScattersConsumeSameOperations:
        return {Report::Type::Rewrite, "MLScattersConsumeSameOperations"};
    case Report::Code::MLWeightedSumOutputsOtherThanWidth:
        return {Report::Type::Loss, "MLWeightedSumOutputsOtherThanWidth"};
    case Report::Code::MLWeightedSumWithoutWidth:
        return {Report::Type::Loss, "MLWeightedSumWithoutWidth"};
    case Report::Code::NeuralNetworksNamedByNoOperation:
        return {Report::Type::Loss, "NeuralNetworksNamedByNoOperation"};
    case Report::Code::MLControlsNamedEmpty:
        return {Report::Type::Loss, "MLControlsNamedEmpty"};
    case Report::Code::MLNetworkListingUnrecorded:
        return {Report::Type::Loss, "MLNetworkListingUnrecorded"};
    case Report::Code::MLGraphsWithoutOperations:
        return {Report::Type::Loss, "MLGraphsWithoutOperations"};
    case Report::Code::MLScatterOutputsWithoutRecordedControl:
        return {Report::Type::Loss, "MLScatterOutputsWithoutRecordedControl"};
    case Report::Code::MLControlSlotsWithoutScatterOutput:
        return {Report::Type::Loss, "MLControlSlotsWithoutScatterOutput"};
    case Report::Code::MLGatherInputsNameNoDNAControl:
        return {Report::Type::Loss, "MLGatherInputsNameNoDNAControl"};
    case Report::Code::MLScatterUnreadMeasureOtherThanDescriptor:
        return {Report::Type::Loss, "MLScatterUnreadMeasureOtherThanDescriptor"};
    case Report::Code::MLJointOutputsTwinnedAsControlScatter:
        return {Report::Type::Rewrite, "MLJointOutputsTwinnedAsControlScatter"};
    case Report::Code::MLLayerRefusedByDNAExport:
        return {Report::Type::Coverage, "MLLayerRefusedByDNAExport"};
    case Report::Code::TwistSwingBlendWeightsNotParallel:
        return {Report::Type::Loss, "TwistSwingBlendWeightsNotParallel"};
    case Report::Code::TwistSwingInputControlsStatedOtherwise:
        return {Report::Type::Loss, "TwistSwingInputControlsStatedOtherwise"};
    case Report::Code::TwistSwingFormNotConsumerForm:
        return {Report::Type::Loss, "TwistSwingFormNotConsumerForm"};
    case Report::Code::TwistSwingAxisAndBlendWeightsNotDefault:
        return {Report::Type::Loss, "TwistSwingAxisAndBlendWeightsNotDefault"};
    case Report::Code::UnitsUnheld:
        return {Report::Type::Loss, "UnitsUnheld"};
    case Report::Code::DNAFileVersionRaised:
        return {Report::Type::Loss, "DNAFileVersionRaised"};
    case Report::Code::JointSideWithoutMirror:
        return {Report::Type::Loss, "JointSideWithoutMirror"};
    case Report::Code::JointMirrorNotReciprocal:
        return {Report::Type::Loss, "JointMirrorNotReciprocal"};
    case Report::Code::VertexMirrorNotReciprocal:
        return {Report::Type::Loss, "VertexMirrorNotReciprocal"};
    case Report::Code::ExpressionPhaseLengthDeclaredOtherwise:
        return {Report::Type::Loss, "ExpressionPhaseLengthDeclaredOtherwise"};
    case Report::Code::ExpressionPhaseOperandUnheld:
        return {Report::Type::Loss, "ExpressionPhaseOperandUnheld"};
    case Report::Code::ExpressionPhaseNumbersNotRanks:
        return {Report::Type::Loss, "ExpressionPhaseNumbersNotRanks"};
    case Report::Code::ExpressionOwnRecordStatesWhatPhasesCarry:
        return {Report::Type::Loss, "ExpressionOwnRecordStatesWhatPhasesCarry"};
    case Report::Code::ExpressionStatedTypeNotDerived:
        return {Report::Type::Loss, "ExpressionStatedTypeNotDerived"};
    case Report::Code::ExpressionRegionListedMoreThanOnce:
        return {Report::Type::Loss, "ExpressionRegionListedMoreThanOnce"};
    case Report::Code::ExpressionMeshDeformationListsSizedApart:
        return {Report::Type::Loss, "ExpressionMeshDeformationListsSizedApart"};
    case Report::Code::ExpressionMeshListedMoreThanOnce:
        return {Report::Type::Loss, "ExpressionMeshListedMoreThanOnce"};
    case Report::Code::ExpressionMeshDeformationsOutOfMeshOrder:
        return {Report::Type::Loss, "ExpressionMeshDeformationsOutOfMeshOrder"};
    case Report::Code::ExpressionPhaseMeshDeformationsNotShared:
        return {Report::Type::Loss, "ExpressionPhaseMeshDeformationsNotShared"};
    case Report::Code::ExpressionPhaseFunctionNotDerived:
        return {Report::Type::Loss, "ExpressionPhaseFunctionNotDerived"};
    case Report::Code::ExpressionPhaseNameNotRecordName:
        return {Report::Type::Loss, "ExpressionPhaseNameNotRecordName"};
    case Report::Code::ExpressionPhasePartsNotRDFRegions:
        return {Report::Type::Loss, "ExpressionPhasePartsNotRDFRegions"};
    case Report::Code::ExportedPhaseDriverNamesNoControl:
        return {Report::Type::Loss, "ExportedPhaseDriverNamesNoControl"};
    case Report::Code::PhaseReferenceUnresolved:
        return {Report::Type::Loss, "PhaseReferenceUnresolved"};
    case Report::Code::PhaseReferenceAbsent:
        return {Report::Type::Loss, "PhaseReferenceAbsent"};
    case Report::Code::ControlDrivesNoExportedPhase:
        return {Report::Type::Loss, "ControlDrivesNoExportedPhase"};
    case Report::Code::ControlDrivesSeveralPhases:
        return {Report::Type::Loss, "ControlDrivesSeveralPhases"};
    case Report::Code::ExpressionDrivenByRewrittenSolverAlone:
        return {Report::Type::Loss, "ExpressionDrivenByRewrittenSolverAlone"};
    case Report::Code::ExpressionPhaseDrivenByRewrittenSolverAlone:
        return {Report::Type::Loss, "ExpressionPhaseDrivenByRewrittenSolverAlone"};
    case Report::Code::PartMemberNamesNoPart:
        return {Report::Type::Loss, "PartMemberNamesNoPart"};
    case Report::Code::PartNeitherRegionNorJointGroup:
        return {Report::Type::Loss, "PartNeitherRegionNorJointGroup"};
    case Report::Code::PartBeyondFlatJointList:
        return {Report::Type::Loss, "PartBeyondFlatJointList"};
    case Report::Code::SplitJointNotExpressible:
        return {Report::Type::Loss, "SplitJointNotExpressible"};
    case Report::Code::SplitMapMaskNamesNoExportedMesh:
        return {Report::Type::Loss, "SplitMapMaskNamesNoExportedMesh"};
    case Report::Code::SplitMapMasksBeyondOne:
        return {Report::Type::Loss, "SplitMapMasksBeyondOne"};
    case Report::Code::SplitMapMasksNameNoSplitMap:
        return {Report::Type::Loss, "SplitMapMasksNameNoSplitMap"};
    case Report::Code::MixRegionSetsBeyondOne:
        return {Report::Type::Loss, "MixRegionSetsBeyondOne"};
    case Report::Code::MixRegionNamesNoSet:
        return {Report::Type::Loss, "MixRegionNamesNoSet"};
    case Report::Code::ShadersAbsent:
        return {Report::Type::Loss, "ShadersAbsent"};
    case Report::Code::ShaderInputNamesNoUVSet:
        return {Report::Type::Loss, "ShaderInputNamesNoUVSet"};
    case Report::Code::ShaderInputUVSetUnheld:
        return {Report::Type::Loss, "ShaderInputUVSetUnheld"};
    case Report::Code::RBFSolverOrPoseNamedOtherThanRig:
        return {Report::Type::Loss, "RBFSolverOrPoseNamedOtherThanRig"};
    case Report::Code::AnimatedMapNamesSplitNotUniquely:
        return {Report::Type::Loss, "AnimatedMapNamesSplitNotUniquely"};
    case Report::Code::AnimatedMapRowOrderConflict:
        return {Report::Type::Loss, "AnimatedMapRowOrderConflict"};
    case Report::Code::RAFAffiliationsPastRig:
        return {Report::Type::Loss, "RAFAffiliationsPastRig"};
    case Report::Code::MembersResolveToNoRigObject:
        return {Report::Type::Loss, "MembersResolveToNoRigObject"};
    case Report::Code::ReferencesNameNoExportedObject:
        return {Report::Type::Loss, "ReferencesNameNoExportedObject"};
    case Report::Code::ReferenceNamesNoRDFObject:
        return {Report::Type::Loss, "ReferenceNamesNoRDFObject"};
    case Report::Code::RecordsBeyondRDFRange:
        return {Report::Type::Loss, "RecordsBeyondRDFRange"};
    case Report::Code::ReferencesBeyondRDFRange:
        return {Report::Type::Loss, "ReferencesBeyondRDFRange"};
    case Report::Code::ActivationBeyondExportedLODs:
        return {Report::Type::Loss, "ActivationBeyondExportedLODs"};
    case Report::Code::LODListIndexRepeated:
        return {Report::Type::Loss, "LODListIndexRepeated"};
    case Report::Code::LODListIndexPastObjects:
        return {Report::Type::Loss, "LODListIndexPastObjects"};
    case Report::Code::LODUnitsNotAllLoaded:
        return {Report::Type::Coverage, "LODUnitsNotAllLoaded"};
    case Report::Code::ParallelColumnsSizedApart:
        return {Report::Type::Loss, "ParallelColumnsSizedApart"};
    case Report::Code::UnitUndeclared:
        return {Report::Type::Loss, "UnitUndeclared"};
    case Report::Code::AnimatedMapRowsPastListing:
        return {Report::Type::Contradiction, "AnimatedMapRowsPastListing"};
    case Report::Code::MeshBlendShapeChannelsPastListing:
        return {Report::Type::Contradiction, "MeshBlendShapeChannelsPastListing"};
    case Report::Code::JointGroupRowsPastListing:
        return {Report::Type::Contradiction, "JointGroupRowsPastListing"};
    case Report::Code::PSDNetListingShortOfDeformedMesh:
        return {Report::Type::Contradiction, "PSDNetListingShortOfDeformedMesh"};
    case Report::Code::SplitMapMaskSizedApartFromMesh:
        return {Report::Type::Contradiction, "SplitMapMaskSizedApartFromMesh"};
    case Report::Code::MeshVertexLayoutPositionsPastNumVertices:
        return {Report::Type::Contradiction, "MeshVertexLayoutPositionsPastNumVertices"};
    case Report::Code::RBFControlWrittenBySeveralSolvers:
        return {Report::Type::Contradiction, "RBFControlWrittenBySeveralSolvers"};
    case Report::Code::RBFSolverReexpressedAsTwist:
        return {Report::Type::Rewrite, "RBFSolverReexpressedAsTwist"};
    case Report::Code::RBFSolverLeftAsItWas:
        return {Report::Type::Rewrite, "RBFSolverLeftAsItWas"};
    case Report::Code::RBFPoseReferencedBeyondItsSolvers:
        return {Report::Type::Rewrite, "RBFPoseReferencedBeyondItsSolvers"};
    case Report::Code::RBFPoseRemovedWithItsSolvers:
        return {Report::Type::Rewrite, "RBFPoseRemovedWithItsSolvers"};
    case Report::Code::FragmentNotRestored:
        return {Report::Type::Rewrite, "FragmentNotRestored"};
    case Report::Code::MLScatterNamesLaterNetworks:
        return {Report::Type::Loss, "MLScatterNamesLaterNetworks"};
    case Report::Code::RBFPoseInputsNameUnpairedRawControl:
        return {Report::Type::Loss, "RBFPoseInputsNameUnpairedRawControl"};
    case Report::Code::MLWeightedSumTermsLeftOut:
        return {Report::Type::Loss, "MLWeightedSumTermsLeftOut"};
    case Report::Code::MLOperationDependenciesLeftOut:
        return {Report::Type::Loss, "MLOperationDependenciesLeftOut"};
    case Report::Code::RBFPoseOutputsNameNoRBFControl:
        return {Report::Type::Loss, "RBFPoseOutputsNameNoRBFControl"};
    case Report::Code::RBFSolverWithoutDeltasLeftOut:
        return {Report::Type::Loss, "RBFSolverWithoutDeltasLeftOut"};
    case Report::Code::MLScatterOutputsNameNoMLControl:
        return {Report::Type::Loss, "MLScatterOutputsNameNoMLControl"};
    case Report::Code::ValidationError:
        return {Report::Type::Invalid, "ValidationError"};
    }
    return {Report::Type::Content, "?"};
}

}  // namespace

Report::Type typeOf(Report::Code code) {
    return factsOf(code).type;
}

const char* codeName(Report::Code code) {
    return factsOf(code).name;
}

Report::Report(pma::MemoryResource* memRes) :
    pImpl{pma::makeScoped(pma::PolyAllocatorCreate<Impl>{memRes}, pma::PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
}

Report::~Report() = default;

void Report::add(Code code, av::ConstArrayView<char> where) {
    assert(factsOf(code).name[0] != '?');
    // On the entry list's own resource: the list then takes the block where it would copy one of another.
    pma::Vector<char> text{pma::PolyAllocator<char>{pImpl->texts.get_allocator().getMemoryResource()}};
    text.reserve(where.size() + 1u);
    text.assign(where.data(), where.data() + where.size());
    text.push_back('\0');
    pImpl->codes.push_back(code);
    pImpl->texts.push_back(std::move(text));
}

std::size_t Report::length() const {
    return pImpl->codes.size();
}

bool Report::empty() const {
    return pImpl->codes.empty();
}

Report::Code Report::code(std::size_t index) const {
    assert(index < pImpl->codes.size());
    return pImpl->codes[index];
}

Report::Type Report::type(std::size_t index) const {
    return typeOf(code(index));
}

av::ConstArrayView<char> Report::where(std::size_t index) const {
    assert(index < pImpl->texts.size());
    const auto& text = pImpl->texts[index];
    return av::ConstArrayView<char>{text.data(), text.size() - 1u};
}

std::size_t Report::numEntries(Type type) const {
    std::size_t n = 0;
    for (const auto recorded : pImpl->codes) {
        if (typeOf(recorded) == type) {
            ++n;
        }
    }
    return n;
}

std::size_t Report::numEntries(Code code) const {
    std::size_t n = 0;
    for (const auto recorded : pImpl->codes) {
        if (recorded == code) {
            ++n;
        }
    }
    return n;
}

av::ConstArrayView<char> Report::summary() const {
    for (std::size_t i = 0; i < pImpl->codes.size(); ++i) {
        if (typeOf(pImpl->codes[i]) == Type::Content) {
            return where(i);
        }
    }
    return pImpl->codes.empty() ? av::ConstArrayView<char>{"", 0u} : where(0u);
}

}  // namespace dna3tools
