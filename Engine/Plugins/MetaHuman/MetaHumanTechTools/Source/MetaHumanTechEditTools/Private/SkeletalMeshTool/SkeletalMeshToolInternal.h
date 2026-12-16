// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MetaHumanSkeletalMeshEditTool.h"
#include "MetaHumanRigEvaluatedState.h"
#include "DNACommon.h"

class IDNAReader;
struct FMeshDescription;
class USkeletalMesh;
class UObject;
class FDNAToSkelMeshMap;
class UPhysicsAsset;

namespace UE::MetaHuman
{
	// ------------------------------------------------------------------------
	// DNA coordinate-space helpers, defined in MetaHumanSkeletalMeshEditToolConfig.cpp. Declared rather than
	// file-static so the mapping can be tested: the conversion is self-inverse, so a wrong mapping cancels
	// itself on a round trip.
	// ------------------------------------------------------------------------
	namespace Private
	{
		// Keys into the config's DNA mesh index map. Only Head is named here: it is the one part every
		// character must declare, carrying the shape every other part is fit relative to.
		namespace HeadFitPartNames
		{
			static const FName Head(TEXT("Head"));
		}

		// The space the solver's loose model data is authored in. Winding travels with the coordinate system.
		FDNAConfig GetSolverDnaConfig(EMetaHumanCharacterOrientation InOrientation);

		// InReader's data in InConfig's space; InReader unchanged when already there, nullptr when invalid.
		// OutBuffer must outlive the returned reader.
		TSharedPtr<IDNAReader> ConvertDnaReaderForSolver(const TSharedPtr<IDNAReader>& InReader, const FDNAConfig& InConfig, TArray<uint8>& OutBuffer);
	}

	// ------------------------------------------------------------------------
	// StateOps. Operations on FState, DNA, and identity models; no mesh updates.
	// ------------------------------------------------------------------------
	namespace StateOps
	{
		using FFaceState = FMetaHumanCharacterIdentity::FState;
		using FBodyState = FMetaHumanCharacterBodyIdentity::FState;
		using FIdentityModels = UMetaHumanSkeletalMeshEditTool::FIdentityModels;
		using FEditState = UMetaHumanSkeletalMeshEditTool::FEditState;
		using FTeethVariantParams = UMetaHumanSkeletalMeshEditTool::FTeethVariantParams;
		using EImportErrorCode = UMetaHumanSkeletalMeshEditTool::EImportErrorCode;

		// -- Migration --
		// Migrates v1 states in place: derives the face from the body and writes converted head vertices back.
		// Failure can partly change both states; discard both on false.
		bool MigrateLegacyV1States(const FIdentityModels& InIdentityModels, FFaceState& InOutFaceState, FBodyState& InOutBodyState);

		// -- DNA --
		// Returns merged DNA, or nullptr for invalid readers or merge failure.
		
		TSharedPtr<IDNAReader> BuildMergedFaceDna(
			const FIdentityModels& InIdentityModels, 
			const FBodyState& InBodyState, 
			const FFaceState& InFaceState, 
			TSharedPtr<IDNAReader> InBodyDna, 
			TSharedPtr<IDNAReader> InFaceDna, 
			bool bInUpdateDescendentFaceJoints);
		// Returns nullptr when the face Dna is invalid; returns the input face Dna unchanged when the reference/face Dna is incompatible or the body Dna is invalid; otherwise returns an aligned reader when alignment is needed.
		TSharedPtr<IDNAReader> AlignFaceDnaWithBody(
			const FIdentityModels& InIdentityModels, 
			TSharedPtr<IDNAReader> InFaceMeshReferenceDna, 
			const FBodyState& InBodyState, 
			const FFaceState& InFaceState, 
			TSharedPtr<IDNAReader> InFaceDna, 
			TSharedPtr<IDNAReader> InBodyDna, 
			bool bInUpdateDescendentFaceJoints);
		// Serializes the face state against a caller-supplied base reader. Returns nullptr when the base Dna
		// is absent or face serialization returns no reader.
		TSharedPtr<IDNAReader> FaceStateToDna(const FFaceState& InFaceState, TSharedPtr<IDNAReader> InBaseDna);
		// Serializes the body state against a caller-supplied base reader. Returns nullptr when the base Dna
		// is absent or body serialization returns no reader.
		TSharedPtr<IDNAReader> BodyStateToDna(const FBodyState& InBodyState, TSharedPtr<IDNAReader> InBaseDna);

		// -- Identity-model vertex queries --
		// Returns the face model's LOD0 vertex count for the head part InPartName.
		int32 GetNumFaceLOD0MeshVertices(const FIdentityModels& InIdentityModels, FName InPartName);
		// Returns the body's LOD0 vertex count, optionally for the combined mesh.
		// Requires FIdentityModels::Body: a fixed body-mesh identity carries none, so callers must establish that
		// it is valid first.
		int32 GetNumBodyLOD0MeshVertices(const FIdentityModels& InIdentityModels, bool bInCombined);
		// Returns the body-to-combined vertex mapping by value. Requires FIdentityModels::Body, as above.
		TArray<int32> GetBodyToCombinedMapping(const FIdentityModels& InIdentityModels);

		// -- State queries --
		TArray<FVector3f> EvaluateFaceGizmos(const FFaceState& InFaceState);
		// Evaluates face gizmo positions from caller-supplied vertices without changing the state.
		TArray<FVector3f> EvaluateFaceGizmosFromVertices(const FFaceState& InFaceState, const TArray<FVector3f>& InVertices);
		TArray<FVector3f> EvaluateFaceLandmarks(const FFaceState& InFaceState);
		// Evaluates face landmarks from caller-supplied vertices without changing the state.
		TArray<FVector3f> EvaluateFaceLandmarksFromVertices(const FFaceState& InFaceState, const TArray<FVector3f>& InVertices);
		// Writes the face model coefficients to OutCoefficients.
		void GetFaceModelCoefficients(const FFaceState& InFaceState, TArray<float>& OutCoefficients);
		int32 SelectFaceVertex(FFaceState& InOutFaceState, const FRay& InRay, FVector& OutHitVertex, FVector& OutHitNormal);
		// Returns the body's region gizmos by value.
		TArray<FVector3f> GetBodyGizmos(const FBodyState& InBodyState);
		int32 SelectBodyVertex(const FBodyState& InBodyState, const FRay& InRay, FVector& OutHitVertex, FVector& OutHitNormal);
		// Returns body constraints, optionally scaled with height.
		TArray<FMetaHumanCharacterBodyConstraint> GetBodyConstraints(const FBodyState& InBodyState, bool bInScaleWithHeight);
		// Returns the body's global delta scale.
		float GetBodyGlobalDeltaScale(const FBodyState& InBodyState);
		// Returns body measurements and includes face-derived input when the face archetype Dna reader is available; otherwise returns degraded body-only measurements.
		TMap<FString, float> GetFaceAndBodyMeasurements(const FIdentityModels& InIdentityModels, const FFaceState& InFaceState, const FBodyState& InBodyState);

		// -- Face mutation cores. Input const; output a NEW mutated state (UCLASS installs it).
		//    Cores that can reject their arguments return TSharedPtr and yield nullptr WITHOUT mutating --
		// Returns a new state with the gizmo position applied; InState is not mutated.
		TSharedRef<FFaceState> SetGizmoPositionCore(const FFaceState& InState, int32 InGizmoIndex, const FVector3f& InPosition, bool bInSymmetric, bool bInEnforceBounds);
		// Returns a new state with the gizmo rotation applied; InState is not mutated.
		TSharedRef<FFaceState> SetGizmoRotationCore(const FFaceState& InState, int32 InGizmoIndex, const FVector3f& InRotation, bool bInSymmetric, bool bInEnforceBounds);
		// Returns a new state with the gizmo scale applied; InState is not mutated.
		TSharedRef<FFaceState> SetGizmoScaleCore(const FFaceState& InState, int32 InGizmoIndex, float InScale, bool bInSymmetric, bool bInEnforceBounds);
		// Returns a new state with the landmark translated; InState is not mutated.
		TSharedRef<FFaceState> TranslateLandmarkCore(const FFaceState& InState, int32 InLandmarkIndex, const FVector3f& InDelta, bool bInSymmetric);
		// The outer preset array must be non-empty and no larger than the weights. Null preset entries are skipped;
		// an all-null non-empty array may produce a no-op blended copy. The start state is not mutated.
		TSharedPtr<FFaceState> BlendFaceRegionCore(const FFaceState& InStartState, int32 InRegionIndex, const TArray<TSharedPtr<const FFaceState>>& InPresetStates, TConstArrayView<float> InPresetWeights, EBlendOptions InBlendOptions, bool bInBlendSymmetrically);

		// -- Body mutation cores --
		// The outer preset array must be non-empty and no larger than the weights. Null preset entries are skipped;
		// an all-null non-empty array may produce a no-op blended copy. The start state is not mutated.
		TSharedPtr<FBodyState> BlendBodyRegionCore(const FBodyState& InStartState, int32 InRegionIndex, EBodyBlendOptions InBodyBlendOptions, const TArray<TSharedPtr<const FBodyState>>& InPresetStates, TConstArrayView<float> InPresetWeights);

		// -- Face variant / evaluation setters (mutate a caller-supplied state in place) --
		// Mutates InOutFaceState by applying the supplied evaluation scales and head scale.
		void ApplyFaceEvaluationSettings(FFaceState& InOutFaceState, const FMetaHumanSkelMeshToolFaceEvaluationSettings& InSettings);
		// Mutates InOutFaceState; INDEX_NONE or an out-of-range index clears the eyelashes weights.
		void SetEyelashesVariant(FFaceState& InOutFaceState, int32 InVariantIndex);
		// No-op (with an error log) when the model's teeth variant table is shorter than the option table.
		void SetTeethVariant(FFaceState& InOutFaceState, const FTeethVariantParams& InTeethParams);
		// Mutates InOutFaceState by setting teeth expression activations from InTeethParams.
		void SetTeethExpressionActivations(FFaceState& InOutFaceState, const FTeethVariantParams& InTeethParams);
		// Mutates InOutFaceState by clamping the texture index to the available high-frequency variants.
		void SetHighFrequencyVariantFromTextureIndex(FFaceState& InOutFaceState, int32 InFaceTextureIndex);

		// -- Fit / conform solver cores --
		// Fits a copy, resolving part names through InIdentityModels. Returns nullptr when the head part is
		// absent, a supplied part is not declared, a vertex count mismatches, or the fit fails.
		TSharedPtr<FFaceState> FitFaceToTargetVertices(const FFaceState& InState, const FIdentityModels& InIdentityModels, const TMap<FName, TArray<FVector3f>>& InTargetVertices, const FFitToTargetOptions& InOptions);
		// Returns a fitted copy or nullptr when fitting fails; optionally resets its neck region.
		TSharedPtr<FFaceState> FitFaceToDna(const FFaceState& InState, TSharedRef<IDNAReader> InFaceDna, const FFitToTargetOptions& InOptions, bool bInResetNeckRegion);
		// Returns a conformed copy or nullptr when input is empty or the solver fails.
		TSharedPtr<FBodyState> ConformBodyState(const FBodyState& InState, const TArray<FVector3f>& InVertices, const TArray<FVector3f>& InJointRotations, bool bInRepose, bool bInEstimateJointsFromMesh);
		// Returns a copy with joints applied or nullptr for empty/mismatched input or setter failure.
		TSharedPtr<FBodyState> SetBodyJointsState(const FBodyState& InState, const TArray<FVector3f>& InTranslations, const TArray<FVector3f>& InRotations, bool bInImportHelperJoints);
		// Returns a copy with the mesh applied or nullptr for empty input or setter failure.
		TSharedPtr<FBodyState> SetBodyMeshState(const FBodyState& InState, const TArray<FVector3f>& InVertices, bool bInRepositionHelperJoints);
		// Returns nullptr when editor-only fitting is unavailable, including non-editor builds, or when fitting fails.
		TSharedPtr<FBodyState> FitBodyToDna(const FBodyState& InState, TSharedRef<IDNAReader> InBodyDna, EMetaHumanCharacterBodyFitOptions InOptions);
		// Returns a copy with pose evaluation forced on, regardless of the base state's prior flag; returns nullptr when deserialization fails.
		TSharedPtr<FBodyState> DeserializePosedBodyState(const FBodyState& InBaseState, const FSharedBuffer& InPosedBodyStateBuffer);
		// Returns a fitted copy or nullptr when body vertices are empty or fitting fails.
		
		TSharedPtr<FFaceState> FitFaceFromBodyVertices(const FFaceState& InFaceState, const TArray<FVector3f>& InBodyVertices);

		// -- Face-from-body cores. Return a new face state; UCLASS installs it, then MeshOps reproduces the mesh --
		// Returns a new face state containing body pose, vertices, and normals. Does not touch meshes or delegates.
		TSharedRef<FFaceState> FaceFromBodyCore(const FFaceState& InFaceState, const FBodyState& InBodyState);

		// -- Conforming vertex extraction that needs only DNA and identity models.
		//    Out-params are empty on every non-Success return --
		// Packs LOD0 vertices per HeadFitPartMeshIndices. Head always; InPartsToFit adds optional parts.
		EImportErrorCode GetMeshForHeadConformingFromDna(const FIdentityModels& InIdentityModels, TSharedRef<IDNAReader> InHeadDna, const TSet<FName>& InPartsToFit, TMap<FName, TArray<FVector3f>>& OutVertices);
		// Clears OutVertices on every non-Success return.
		EImportErrorCode GetMeshForBodyConformingFromDna(const FIdentityModels& InIdentityModels, TSharedRef<IDNAReader> InBodyDna, TSharedPtr<IDNAReader> InHeadDna, TArray<FVector3f>& OutVertices);
		// Combines a FaceArchetype-mesh-0 head block with a body-sized InOutBodyVertices. Failures empty InOutBodyVertices.
		EImportErrorCode CombineHeadAndBodyVerticesForConforming(const FIdentityModels& InIdentityModels, const TArray<FVector3f>& InHeadVertices, TArray<FVector3f>& InOutBodyVertices);
		// FaceArchetype mesh 0 from InHeadDna, for scattering into a body-conform target.
		EImportErrorCode GetHeadVerticesForBodyConformingFromDna(const FIdentityModels& InIdentityModels, TSharedRef<IDNAReader> InHeadDna, TArray<FVector3f>& OutHeadVertices);
		// Clears both outputs on failure, including mismatched result counts; writes matching joint translations and rotations on success.
		EImportErrorCode GetJointsForBodyConformingFromDna(const FIdentityModels& InIdentityModels, TSharedRef<IDNAReader> InBodyDna, TArray<FVector3f>& OutJointWorldTranslations, TArray<FVector3f>& OutJointRotations);
	}


	// ------------------------------------------------------------------------
	// MeshOps. Mesh reproduction from StateOps values + meshes/maps + explicit environment inputs.
	// Never broadcasts.
	// ------------------------------------------------------------------------
	namespace MeshOps
	{
		using FFaceState = FMetaHumanCharacterIdentity::FState;
		using FBodyState = FMetaHumanCharacterBodyIdentity::FState;
		using FIdentityModels = UMetaHumanSkeletalMeshEditTool::FIdentityModels;
		using EImportErrorCode = UMetaHumanSkeletalMeshEditTool::EImportErrorCode;

		// -- Mesh reproduction. DNA maps are passed as shared pointers so the
		//    UpdateSkelMeshFromDNA rebuild can be synced back into the caller's shared map object. --
		// The preview merged mesh and mapping are the tool's environment inputs, passed explicitly: null
		// preview mesh = no merged-preview update.
		// Mutates the caller-owned face mesh and optional merged preview; a null preview skips preview mutation. The shared map is synchronized if mesh update rebuilds it, and no delegate is broadcast.
		void ReproduceFaceMesh(USkeletalMesh* InFaceMesh, TSharedPtr<FDNAToSkelMeshMap> InFaceDnaMap, const FFaceState& InFaceState, const FMetaHumanRigEvaluatedState& InVerticesAndNormals, ELodUpdateOption InUpdateOption, USkeletalMesh* InPreviewMergedHeadAndBody, const FMergedMeshMapping* InPreviewMergedMeshMapping);
		// Mutates the caller-owned body mesh and optional merged preview; a null preview skips preview mutation. Requires a valid, non-null body DNA map and updates it when Dna state is written. When bInUpdateDnaState is false, temporarily writes neutral/reference-pose joint data into the body mesh and restores it before returning; this mutation window is not thread-safe. No delegate is broadcast.
		void ReproduceBodyMesh(USkeletalMesh* InBodyMesh, TSharedRef<FDNAToSkelMeshMap> InBodyDnaMap, const FBodyState& InBodyState, const FMetaHumanRigEvaluatedState& InVerticesAndNormals, ELodUpdateOption InUpdateOption, bool bInUpdateDnaState, USkeletalMesh* InPreviewMergedHeadAndBody, const FMergedMeshMapping* InPreviewMergedMeshMapping, TSharedRef<IDNAReader> InArchetypeBodyDna);
		
		// Temporarily mutates the body reference pose from state and restores it afterward.
		void UpdateBodyMeshNeutralJointsFromState(USkeletalMesh* InBodyMesh, const FBodyState& InBodyState, TSharedRef<IDNAReader> InArchetypeBodyDna);
		
		/**
		 * bUseJointTransforms selects solved BodyState neutral transforms or the fixed catalog's body mesh.
		 * Solved transforms may differ from the archetype; an empty source makes UpdateBindPose a no-op.
		 */
		struct FFaceBindPoseSource
		{
			// Fixed mode uses the selected catalog's body mesh, which the body target is a copy of.
			// The archetype body joint filter excludes bones absent from the reader.
			
			USkeletalMesh* CombinedOrBodyMesh = nullptr;

			// Follow archetype body DNA joint order; initialization does not validate it.
			TArray<FVector3f> JointTranslations;
			TArray<FRotator3f> JointRotations;
			bool bUseJointTransforms = false;

			// Joint names map transform indices and filter mesh-sourced sync.
			// Uses body-archetype DNA in parametric mode and combined-archetype DNA in fixed mode.
			TSharedPtr<IDNAReader> ArchetypeBodyDna;
		};

		// Writes face bind pose from joint transforms or name-matched source-mesh bones, filtered when archetype DNA is supplied.
		// Empty sources do nothing; no delegate is broadcast.
		void UpdateBindPose(const FFaceBindPoseSource& InSource, USkeletalMesh* InTargetFaceMesh);

		// Binds the face-only joints of InFaceMesh (DNA joints below the top joint, not named in InBodyJointsDna, with the same
		// parent in the mesh) to the neutral pose of InStateDna, and attaches InStateDna to the mesh. Only the bind pose changes:
		// vertices stay where they are, and joints shared with the body keep the pose the body alignment gives them. RigLogic
		// then poses the face joints about the pivots the face state was fitted with. Rebuilds the mesh and InOutFaceDnaMap.
		// Returns the number of joints bound. No delegate is broadcast.
		int32 BindFaceJointsToStateDna(
			USkeletalMesh* InFaceMesh,
			TSharedRef<FDNAToSkelMeshMap>& InOutFaceDnaMap,
			TSharedRef<IDNAReader> InStateDna,
			const IDNAReader& InBodyJointsDna,
			EMetaHumanCharacterOrientation InOrientation);

		// -- Face-from-body reproduction. UCLASS installs the StateOps face-state result before calling this --
		// Updates caller-owned face mesh/map from installed, evaluated state, then optionally syncs bind pose from
		// state/config, not the body target.
		// Preview updates need both mesh and mapping; no delegate is broadcast.
		void ReproduceFaceAfterBody(USkeletalMesh* InFaceMesh, const FFaceBindPoseSource& InBindPoseSource, TSharedPtr<FDNAToSkelMeshMap> InFaceDnaMap, const FFaceState& InInstalledFaceState, const FMetaHumanRigEvaluatedState& InFaceVerticesAndNormals, ELodUpdateOption InUpdateOption, bool bInUpdateNeutral, USkeletalMesh* InPreviewMergedHeadAndBody, const FMergedMeshMapping* InPreviewMergedMeshMapping);

		// -- Neck adaptation. SnapshotNeckAdaptInputs reads the combined mesh; AdaptNeckState is a pure state transform --
		struct FNeckAdaptInputs
		{
			TArray<FMatrix44f> BodyJoints;
			TArray<FVector3f> CombinedVertices;
		};
		// Reads combined LOD N for face DNA LODs 2*N and 2*N+1, with rows in mesh iteration order
		// (the head prefix is already in even-face-LOD DNA order) and columns in combined-DNA joint order.
		// InHeadMeshIndexPerLOD comes from FMetaHumanCharacterIdentity::GetHeadMeshIndicesForSkinWeightUpdate for InFaceDna; a body LOD
		// whose face LODs have no head mesh gets an empty block. A missing DNA bone, LOD0 head mesh, required source LOD or short head
		// prefix rejects with empty output; extra mesh-bone influences are dropped.
		bool BuildCombinedSkinWeightsFromMesh(USkeletalMesh* InCombinedHeadBodyMesh, const IDNAReader& InCombinedArchetypeDna, const IDNAReader& InFaceDna, TConstArrayView<int32> InHeadMeshIndexPerLOD, TArray<TPair<int32, TArray<FFloatTriplet>>>& OutWeights);
		// Stages head weights and section bone maps for the requested skeletal LOD before applying them. Failure leaves the mesh unchanged.
		// Call MapJoints on InDnaMap first; the caller synchronizes the MeshDescription and rebuilds afterward.
		bool TryWriteSkinWeightsFromDna(USkeletalMesh* InSkelMesh, const FDNAToSkelMeshMap& InDnaMap, const IDNAReader& InDna, int32 InDnaMeshIndex, int32 InLODIndex);
		// Writes the head weights of every skeletal LOD that the DNA map, the DNA and InHeadMeshIndexPerLOD (from
		// FMetaHumanCharacterIdentity::GetHeadMeshIndicesForSkinWeightUpdate) also have. A LOD without a head mesh keeps its weights,
		// as the body weight transfer leaves it unchanged in the DNA. Returns false, with the mesh unchanged, only when LOD0 fails; a
		// failed later LOD is logged and keeps its weights. Same preconditions as TryWriteSkinWeightsFromDna.
		bool TryWriteHeadSkinWeightsFromDnaForAllLODs(USkeletalMesh* InSkelMesh, const FDNAToSkelMeshMap& InDnaMap, const IDNAReader& InDna, TConstArrayView<int32> InHeadMeshIndexPerLOD);
		// Blends and snaps fixed-body neck weights into the face, writes the weights of every face LOD, and rebuilds the mesh/map.
		// Does not replace attached DNA, positions, or bind pose; no delegate is broadcast.
		bool TransferCombinedBodySkinWeightsToFace(const FIdentityModels& InIdentityModels, TNotNull<USkeletalMesh*> InCombinedHeadBodyMesh, TSharedRef<IDNAReader> InCombinedArchetypeDna, const FFaceState& InFaceState, TNotNull<USkeletalMesh*> InFaceMesh, TSharedRef<FDNAToSkelMeshMap> InFaceDnaMap);
		// DNA-side counterpart of TransferCombinedBodySkinWeightsToFace for a face DNA with its own skin weights (e.g. an autorig):
		// blends the combined mesh's neck weights into them and snaps the seam. Returns the updated DNA, or null on failure.
		TSharedPtr<IDNAReader> UpdateFaceDnaSkinWeightsFromCombinedMesh(const FIdentityModels& InIdentityModels, TNotNull<USkeletalMesh*> InCombinedHeadBodyMesh, TSharedRef<IDNAReader> InCombinedArchetypeDna, const FFaceState& InFaceState, TSharedRef<IDNAReader> InFaceDna);
		// Snapshots targets in face-model space and mesh vertex order; the combined mesh head prefix must already be
		// in face-DNA order. Unavailable inputs, a short head prefix or nonfinite positions return empty arrays.
		FNeckAdaptInputs SnapshotNeckAdaptInputs(USkeletalMesh* InCombinedHeadBodyMesh, TSharedRef<IDNAReader> InCombinedArchetypeDna, EMetaHumanCharacterOrientation InOrientation, const IDNAReader* InFaceDna);
		// Returns a new face state from the snapshot without mutating the input state, meshes, or delegates.
		TSharedRef<FFaceState> AdaptNeckState(const FFaceState& InFaceState, const FNeckAdaptInputs& InInputs);

		// -- DNA apply to mesh --
		// Mutates the caller-owned face mesh with joint, skin-weight, and Dna data, then syncs the rebuilt shared map; no delegate is broadcast.
		void ApplyDnaToFaceMeshJointsOnly(USkeletalMesh* InFaceMesh, TSharedPtr<FDNAToSkelMeshMap> InFaceDnaMap, TSharedRef<IDNAReader> InMergedDna);
		// Validates the body DNA joint, LOD, mesh, and vertex counts against the target mesh and map before applying the update. On incompatibility, leaves the body mesh and shared map unchanged and returns false; on success, mutates the body mesh in place and synchronizes the rebuilt shared map.
		bool UpdateBodyMeshFromDnaInPlace(USkeletalMesh* InBodyMesh, TSharedPtr<FDNAToSkelMeshMap> InBodyDnaMap, TSharedRef<IDNAReader> InBodyDNAReader);
		// Mutates the body mesh for a build, synchronizes the rebuilt shared map, and refreshes state-derived normals and mesh-description data. This function is void and does not report failures from delegated updates; if a delegated operation fails, partial mesh or map mutation may remain.
		void UpdateBodyMeshFromDnaForBuild(USkeletalMesh* InBodyMesh, TSharedPtr<FDNAToSkelMeshMap> InBodyDnaMap, TSharedRef<IDNAReader> InBodyDNAReader, const FBodyState& InBodyState);

		// -- Conform iteration writes and debug bones --
		// Resets OutDebugBoneTransforms, fills it from joint transforms, and updates both caller-owned meshes at LOD0Only.
		// Returns true without broadcasting.
		bool UpdateMeshesFromConformIteration(USkeletalMesh* InFaceMesh, USkeletalMesh* InBodyMesh, TSharedPtr<FDNAToSkelMeshMap> InFaceDnaMap, TSharedPtr<FDNAToSkelMeshMap> InBodyDnaMap, const FFaceState& InFaceState, const FBodyState& InBodyState, const FMetaHumanRigEvaluatedState& InBodyVerticesAndNormals, const FMetaHumanRigEvaluatedState& InFaceVerticesAndNormals, const TArray<FVector3f>& InJointPositions, const TArray<FRotator3f>& InJointRotations, TSharedRef<IDNAReader> InArchetypeBodyDna, TArray<FTransform>& OutDebugBoneTransforms);
		// Resets the output, then fills debug transforms from the archetype body reader.
		void GetDebugBoneTransforms(USkeletalMesh* InBodyMesh, TSharedPtr<FDNAToSkelMeshMap> InBodyDnaMap, const FBodyState& InBodyState, TSharedRef<IDNAReader> InArchetypeBodyDna, TArray<FTransform>& OutDebugBoneTransforms);

		// -- Physics and combined mesh --
		// Mutates the caller-owned physics asset's body volumes and non-user constraints; user constraints are preserved, and there is no return status or delegate broadcast.
		void UpdatePhysicsAssetFromBodyState(TNotNull<UPhysicsAsset*> InPhysicsAsset, const FBodyState& InBodyState);
		// Delegates to the asset-creating merge path with InAssetPathAndName and returns the newly created UObject pointer. Ownership and persistence follow that merge path's outer convention; measurement attachment remains the caller's responsibility.
		USkeletalMesh* CreateCombinedFaceAndBodyMesh(USkeletalMesh* InFaceMesh, USkeletalMesh* InBodyMesh, const FString& InAssetPathAndName);

		// -- Template-mesh conforming extraction (touches meshes, so it belongs in MeshOps).
		//    Out-params are EMPTY on every non-Success return (matches the StateOps DNA siblings) --
		// Clears OutVertices on entry and on every non-Success result; invalid readers, meshes, or extraction failures return an error. In non-editor builds, editor-only extraction is not performed; the output remains empty and the function returns Success.
		EImportErrorCode GetDataForConforming(const FIdentityModels& InIdentityModels, const UMetaHumanSkeletalMeshEditTool::FConformTemplateMeshes& InTemplateMeshes, const UMetaHumanSkeletalMeshEditTool::FImportFromTemplateParams& InImportParams, TMap<FName, TArray<FVector3f>>& OutVertices);
		// Clears OutVertices on entry and on every failure; invalid templates, readers, or mappings return an error. In non-editor builds, editor-only extraction is not performed; the output remains empty and the function returns Success.
		EImportErrorCode GetMeshForBodyConformingFromMeshes(const FIdentityModels& InIdentityModels, UObject* InBodyTemplateMesh, UObject* InHeadTemplateMesh, bool bInMatchVerticesByUVs, TArray<FVector3f>& OutVertices);
		// FaceArchetype mesh 0 from a mesh head, for scattering into a body-conform target.
		EImportErrorCode GetHeadVerticesForBodyConformingFromMesh(const FIdentityModels& InIdentityModels, UObject* InHeadTemplateMesh, bool bInMatchVerticesByUVs, TArray<FVector3f>& OutHeadVertices);
		// Clears both outputs on entry and on every failure, including an unmapped bone; successful outputs are sized to the reader's joint count. In non-editor builds, editor-only extraction is not performed; both outputs remain empty and the function returns Success.
		EImportErrorCode GetJointsForBodyConformingFromMesh(const FIdentityModels& InIdentityModels, USkeletalMesh* InSkelMesh, TArray<FVector3f>& OutJointWorldTranslations, TArray<FVector3f>& OutJointRotations);
	}
	// ------------------------------------------------------------------------
	// Construction. Builds editing state, meshes, and identity models.
	// ------------------------------------------------------------------------
	namespace Construction
	{
		using FBodyState = FMetaHumanCharacterBodyIdentity::FState;
		using FIdentityModels = UMetaHumanSkeletalMeshEditTool::FIdentityModels;
		using FIdentityModelInitParams = UMetaHumanSkeletalMeshEditTool::FIdentityModelInitParams;
		using FEditState = UMetaHumanSkeletalMeshEditTool::FEditState;
		using FCreationParams = UMetaHumanSkeletalMeshEditTool::FCreationParams;

		/** Name for the DNA copied into a generated mesh: DNA_<Prefix>_<Part>, or NAME_None (keep the source name) if InPrefix is empty. */
		FName MakeGeneratedDNAName(const FString& InPrefix, const TCHAR* InPart);

		/** Loads the face mesh from face DNA or the configured archetype. Returns nullptr on failure after logging an error. */
		USkeletalMesh* GenerateFaceSKMFromStateDNAOrArchetype(const FEditState& InState, const FCreationParams& InParams);

		/** Loads the body mesh from body DNA or the configured archetype. Returns nullptr on failure after logging an error. */
		USkeletalMesh* GenerateBodySKMFromStateDNAOrArchetype(const FEditState& InState, const FCreationParams& InParams);

		/**
		 * Creates models; missing face archetype data or model-init failure triggers a check.
		 * Loads optional body/combined DNA paths when set; failed loads leave readers null.
		 */
		FIdentityModels CreateIdentityModels(const FIdentityModelInitParams& InParams);

		/**
		 * Creates a face mesh from InDNAReader/InSkeleton in InOuter's package without broadcasting.
		 * Logs failure and returns nullptr.
		 */
		USkeletalMesh* CreateFaceMeshFromDna(USkeleton* InSkeleton, TNotNull<UObject*> InOuter, const TSharedPtr<IDNAReader>& InDNAReader);

		/**
		 * Creates a body mesh from InDNAReader/InSkeleton in InOuter's package without broadcasting.
		 * Logs failure and returns nullptr.
		 */
		USkeletalMesh* CreateBodyMeshFromDna(USkeleton* InSkeleton, TNotNull<UObject*> InOuter, const TSharedPtr<IDNAReader>& InDNAReader);

		/**
		 * Copies InArchetype into InOuter with a unique InCharacterName-based name; copy failure returns nullptr.
		 * Applies InBodyState volumes/non-user constraints; the caller keeps the asset alive.
		 */
		UPhysicsAsset* CreatePhysicsAssetForCharacter(TNotNull<UPhysicsAsset*> InArchetype, const FString& InCharacterName, TNotNull<UObject*> InOuter, const FBodyState& InBodyState);
	}
}
