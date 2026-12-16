// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Math/Ray.h"
#include "Misc/NotNull.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/Object.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtr.h"
#include "Memory/SharedBuffer.h"

#include "SkelMeshDNAUtils.h"
#include "MetaHumanBodyType.h"
#include "MetaHumanSkelMeshToolEditState.h"
#include "MetaHumanCharacterIdentity.h"
#include "MetaHumanCharacterBodyIdentity.h"
#include "MetaHumanMeshMerge.h"

#include "Tools/CharacterEditAssetLock.h"
#include "Tools/CharacterEditToolBase.h"

#include "MetaHumanSkeletalMeshEditTool.generated.h"

#define UE_API METAHUMANTECHEDITTOOLS_API

class UAsyncFunctionResultVoid;
class USkeletalMesh;
class USkeleton;
class UStaticMesh;
class UPhysicsAsset;
class IDNAReader;
class FDNAToSkelMeshMap;
class UMetaHumanSkeletalMeshEditToolConfig;
struct FMetaHumanIdentityBodyMesh;
struct FMetaHumanRigEvaluatedState;

namespace UE::MetaHuman::MeshOps
{
	// Face bind-pose source: fixed catalog combined mesh, parametric state joint transforms, or empty; see SkeletalMeshToolInternal.h.
	struct FFaceBindPoseSource;
	// Neck-adapt snapshot of a combined head/body mesh; see SkeletalMeshToolInternal.h.
	struct FNeckAdaptInputs;
}

// Delegates
DECLARE_MULTICAST_DELEGATE(FMetaHumanSkelMeshToolStateChanged);
DECLARE_MULTICAST_DELEGATE_OneParam(FMetaHumanSkelMeshToolMeshUpdated, bool /*bNeedsUpdateComponent*/);
/**
 * Requests one host RebuildTargetsAndAttach call to replace invalidated targets.
 * Attachment does not broadcast this event; DNA targets remain solver-unsynced.
 */
DECLARE_MULTICAST_DELEGATE(FMetaHumanSkelMeshToolTargetsInvalidated);

/** How much of the target set RebuildTargets(AndAttach) regenerates from committed state. */
enum class EMetaHumanSkelMeshRebuildScope : uint8
{
	/** Regenerate both targets from committed state. This is the default scope. */
	All,
	/** Regenerate only the face target. */
	Face,
	/** Regenerate only the body target. */
	Body,
	/** Regenerate only targets whose synced-to-active-state flag is false. */
	Invalidated,
};

/**
 * Host retains meshes/maps and attaches weak views through SetMeshTargets or RebuildTargetsAndAttach; retain meshes through
 * reachable reflected references, AddReferencedObjects, or TStrongObjectPtr.
 * Mark transactional containing properties NonTransactional: undo does not restore unreflected maps.
 */
USTRUCT()
struct FMetaHumanSkelMeshToolMeshTargets
{
	GENERATED_BODY()

	UPROPERTY()
	TObjectPtr<USkeletalMesh> FaceMesh;

	UPROPERTY()
	TObjectPtr<USkeletalMesh> BodyMesh;

	/** DNA map for face mesh updates. Not reflected. */
	TSharedPtr<FDNAToSkelMeshMap> FaceDnaMap;

	/** DNA map for body mesh updates. Not reflected; the host retains it with the mesh. */
	TSharedPtr<FDNAToSkelMeshMap> BodyDnaMap;
};

/**
 * Uses the combined head/body source for neck adaptation when set; otherwise uses state-driven face-from-body updates.
 */
struct FMetaHumanSkelMeshToolNeckAdaptParams
{
	/** Combined head+body archetype DNA (drives joint mapping in the neck adapt). */
	TSharedPtr<IDNAReader> CombinedArchetypeDna;

	/** Resolves the combined head+body mesh for the current body type. */
	TFunction<USkeletalMesh*(EMetaHumanBodyType)> GetCombinedBodyMesh;
};

/**
 * Coordinates models, sculpting, meshes, imports, physics assets, transactions, and delegate order.
 * OnCommitted follows commits and PostEditUndo, not revert/cancel, which leave committed state and the host's saved copy unchanged.
 */
UCLASS(MinimalAPI, Transient)
class UMetaHumanSkeletalMeshEditTool : public UCharacterEditToolBase
{
	GENERATED_BODY()

public:

	using FFaceState = FMetaHumanCharacterIdentity::FState;
	using FBodyState = FMetaHumanCharacterBodyIdentity::FState;
	using FEditState = FMetaHumanSkelMeshToolEditState;

	enum class EImportErrorCode : uint8
	{
		FittingError,
		InvalidInputData,
		InvalidInputBones,
		InvalidHeadMesh,
		InvalidPartMesh,
		NoHeadMeshPresent,
		IdentityNotConformed,
		GeneralError,
		CombinedBodyCannotBeImportedAsWholeRig,
		Success
	};

	enum class EBodyMeshUpdateMode : uint8
	{
		/** Fast update for interactive drags: only data needed for immediate rendering. */
		Minimal,
		/** Full update; run once the interaction completes. */
		Full
	};

	/** Groups face/body identity models and the archetype readers used together. */
	struct FIdentityModels
	{
		TSharedPtr<FMetaHumanCharacterIdentity> Face;
		TSharedPtr<FMetaHumanCharacterBodyIdentity> Body;
		TSharedPtr<IDNAReader> FaceArchetypeDna;
		TSharedPtr<IDNAReader> BodyArchetypeDna;
		TSharedPtr<IDNAReader> CombinedArchetypeDna;

		/** DNA mesh index per head part name; the character's head mesh layout. */
		TMap<FName, int32> HeadFitPartMeshIndices;
	};

	/** Explicit inputs for creating one face+body identity-model pair (no template enum). */
	struct FIdentityModelInitParams
	{
		FString FaceModelPath;
		FString BodyModelPath;
		FString LegacyBodiesPath;
		FString CombinedBodyDnaPath;
		FString FaceArchetypeDnaPath;
		FString BodyArchetypeDnaPath;
		EMetaHumanCharacterOrientation HeadOrientation = EMetaHumanCharacterOrientation::Y_UP;

		/** DNA mesh index per head part name. Must include Head. */
		TMap<FName, int32> HeadFitPartMeshIndices;
	};

	/** Groups the scalar parameters used to apply teeth geometry and expression variants. */
	struct FTeethVariantParams
	{
		float ToothLength = 0.0f;
		float ToothSpacing = 0.0f;
		float UpperShift = 0.0f;
		float LowerShift = 0.0f;
		float Overbite = 0.0f;
		float Overjet = 0.0f;
		float WornDown = 0.0f;
		float Polycanine = 0.0f;
		float RecedingGums = 0.0f;
		float Narrowness = 0.0f;
		float Variation = 0.0f;
		float JawOpen = 0.0f;
		bool bShowTeethExpression = false;
	};

	/** Import options for template-mesh conforming. */
	struct FImportFromTemplateParams
	{
		bool bMatchVerticesByUVs = false;

		/** Optional head parts fit from a SKELETAL head template's own sections. Empty fits the head shape alone. */
		TSet<FName> PartsToFit;

		EAlignmentOptions AlignmentOptions = EAlignmentOptions::ScalingRotationTranslation;
	};

	/** Caller-supplied meshes used by conforming. PartMeshes: unknown parts ignored, missing parts left unfit. */
	struct FConformTemplateMeshes
	{
		TNotNull<UObject*> TemplateMesh;
		TMap<FName, UObject*> PartMeshes;
	};

	/** Inputs for one template-conform run. Each entry point reads only the fields it needs. */
	struct FConformFromTemplateParams
	{
		/** Head template (skeletal mesh, static mesh, or UDNA). Null skips the head. */
		UObject* HeadMesh = nullptr;

		/** Body template (skeletal mesh, static mesh, or UDNA). Null skips the body; ImportBody* reject it. */
		UObject* BodyMesh = nullptr;

		/** Per-part templates when HeadMesh is a static mesh. Ignored for UDNA heads. */
		TMap<FName, UObject*> PartMeshes;

		/** Match mesh template vertices by UV rather than vertex order. Ignored for UDNA. */
		bool bMatchVerticesByUVs = true;

		/** Conform the head only, even when BodyMesh is set. */
		bool bIsolateHeadFromBody = false;

		/** Extra head parts to fit from a skeletal or UDNA head. Empty fits the head shape alone. */
		TSet<FName> PartsToFit;

		/** Which components of the head alignment the fit is allowed to solve. */
		EAlignmentOptions AlignmentOptions = EAlignmentOptions::ScalingRotationTranslation;

		/** Body conform options. Ignored in full when IsBodyModelValid() is false. */
		bool bTargetIsInMetaHumanAPose = true;
		bool bEstimateJointsFromMesh = false;
		bool bAutoRigHelperJoints = true;
		bool bImportHelperJoints = true;
	};

	/** Per-part outcome of ConformFromTemplate. Read a status only when its Attempted flag is set. */
	struct FConformFromTemplateResult
	{
		EImportErrorCode HeadStatus = EImportErrorCode::Success;
		EImportErrorCode BodyStatus = EImportErrorCode::Success;

		/** False when that part was skipped - no mesh supplied, isolated, or no body model on this character. */
		bool bHeadAttempted = false;
		bool bBodyAttempted = false;

		/** True when at least one part changed the live state, and so there is something to commit. */
		bool bAnyChangeApplied = false;
	};

	/** Supplies models, asset paths, and mode switches used during initialization. */
	struct FCreationParams
	{
		/** Outer package for generated skeletal-mesh assets. */
		TNotNull<UObject*> OuterForGeneratedAssets = GetTransientPackage();

		/** Names the DNA copied into generated meshes (DNA_<Prefix>_Face/Body). Empty keeps the archetype DNA's name. */
		FString GeneratedAssetNamePrefix;

		/** Interchange import from DNA vs. content-mesh duplication. */
		bool bCreateMeshFromDNA = false;

		/** Build archetype meshes from DNA (true) vs. always load prebuilt (false). */
		bool bBuildArchetypeMeshesFromDna = false;

		/** Prebuilt archetype meshes to duplicate when not building from DNA. */
		FSoftObjectPath FaceArchetypeMeshAsset;
		FSoftObjectPath BodyArchetypeMeshAsset;

		/** Resolved skeletons the meshes are built against from DNA. */
		USkeleton* FaceSkeleton = nullptr;
		USkeleton* BodySkeleton = nullptr;

		/** Identity models used to restore states from saved data and after undo. */
		TSharedPtr<FIdentityModels> IdentityModels;

		/** Neck-adapt data; unset -> state-driven face-from-body. */
		TOptional<FMetaHumanSkelMeshToolNeckAdaptParams> NeckAdaptParams;
	};

	/** Shallow snapshot (shared refs) of both live states. */
	struct FStateSnapshot
	{
		TSharedRef<const FFaceState> Face;
		TSharedRef<const FBodyState> Body;
	};

public:

	/**
	 * Creates empty live states; call Initialize before using identity models.
	 * Use on the editor/game thread and retain through UObject references.
	 */
	UMetaHumanSkeletalMeshEditTool();

	/**
	 * The optional head parts this character declares a DNA mesh for, excluding the head itself, ordered by
	 * DNA mesh index. Empty means the head is the only fittable geometry.
	 */
	UE_API TArray<FName> GetOptionalHeadFitPartNames() const;

	/** Whether this character declares a DNA mesh for InPartName, and so whether a template can be fit to it. */
	UE_API bool HasHeadFitPart(FName InPartName) const;

	/** Broadcast after the live face state changes. Broadcasts occur on the editor/game thread. */
	FMetaHumanSkelMeshToolStateChanged OnFaceStateChanged;
	/** Broadcast after the live body state changes. Face-coupled operations may broadcast the face delegate afterward. */
	FMetaHumanSkelMeshToolStateChanged OnBodyStateChanged;
	/** Broadcast after the face mesh is updated. The boolean requests component refresh when true. */
	FMetaHumanSkelMeshToolMeshUpdated OnFaceMeshUpdated;
	/** Broadcast after the body mesh is updated. The boolean requests component refresh when true. */
	FMetaHumanSkelMeshToolMeshUpdated OnBodyMeshUpdated;
	/** Broadcast when target identity changes or a target becomes out of sync with active state. */
	FMetaHumanSkelMeshToolTargetsInvalidated OnTargetsInvalidated;

	// =========================================================================
	// Internal tool logic preserves state, mesh, and delegate invariants.
	// =========================================================================

	static FIdentityModels CreateIdentityModels(const FIdentityModelInitParams& InParams);

	/**
	 * Optional, independent face variants; unset settings preserve existing variants rather than clear them.
	 */
	struct FInitExtensionParams
	{
		/** Eyelash variant applied when states are materialized, before any face-from-body. */
		TOptional<int32> EyelashesVariantIndex;

		/** Teeth variant and expression activations applied when states are materialized, before any face-from-body. */
		TOptional<FTeethVariantParams> Teeth;
	};

	/** Everything needed to bring the tool up for one character. Supplied once, via Initialize(). */
	struct FInitParams
	{
		/**
		 * Identity config this tool derives everything from: the solver models, the archetype meshes, and whether
		 * the body is parametric or a fixed catalog selection. Required - there is nothing to build without it.
		 */
		TNotNull<const UMetaHumanSkeletalMeshEditToolConfig*> Config;

		/**
		 * Seed state for the live face/body. Empty face/body payloads mean "never committed" and start the
		 * character from the config's archetype, which is what a newly registered character wants.
		 */
		FEditState InitialState;

		/** Session label unlabeled commits use. Empty selects the default per-commit labels. */
		FText TransactionSessionName;

		/** Registry id used by tool builders. */
		FName ToolName;

		/** Outer package for the generated skeletal-mesh assets. */
		TNotNull<UObject*> OuterForGeneratedAssets = GetTransientPackage();

		/**
		 * Names the DNA copied into generated meshes (DNA_<Prefix>_Face/Body), typically the character name, so it is not
		 * mistaken for the archetype's. Empty keeps the archetype DNA's name.
		 */
		FString GeneratedAssetNamePrefix;

		// Host-owned targets are attached after Initialize through RebuildTargetsAndAttach.

		/** Optional additions layered onto the archetype; all unset builds the archetype as authored. */
		FInitExtensionParams Extensions;
	};

	/**
	 * Call once on the editor/game thread to initialize live and committed state from InParams; no targets are generated.
	 * Logs failures and returns false; do not use the tool after failure.
	 */
	UE_API bool Initialize(const FInitParams& InParams);

	/** Returns the currently attached targets. */
	UE_API FMetaHumanSkelMeshToolMeshTargets GetAttachedTargets() const;

	/**
	 * Builds scoped targets from committed state without attaching; keeps other targets, including live edits, and returns
	 * null mesh/map pairs for failures.
	 * Committed state stays unchanged; host retains meshes/maps, protects meshes from GC, and manages live-preview consistency.
	 */
	[[nodiscard]] UE_API FMetaHumanSkelMeshToolMeshTargets RebuildTargets(EMetaHumanSkelMeshRebuildScope InScope) const;

	/**
	 * Rebuilds and weakly attaches scoped targets; failures detach, while DNA targets remain solver-unsynced.
	 * Leaves out-of-scope targets unchanged.
	 */
	[[nodiscard]] UE_API FMetaHumanSkelMeshToolMeshTargets RebuildTargetsAndAttach(EMetaHumanSkelMeshRebuildScope InScope = EMetaHumanSkelMeshRebuildScope::All);

	/** Supplies the host-owned targets to the tool's weak views. */
	UE_API void SetMeshTargets(const FMetaHumanSkelMeshToolMeshTargets& InTargets);

	/** Returns the fixed body catalog from the initialized config. */
	UE_API TConstArrayView<FMetaHumanIdentityBodyMesh> GetAvailableBodyMeshes() const;

	/** Returns the currently selected fixed body name. */
	UE_API FName GetSelectedBodyMesh() const;

	/** For scripts: GetSelectedBodyMesh, raising a script error when the tool no longer edits a character. */
	UFUNCTION(meta = (PythonCallable, ScriptName = "GetSelectedBodyMesh"), Category = "MetaHuman|Sculpt")
	UE_API FName ScriptGetSelectedBodyMesh() const;

	/** For scripts: the names of the fixed bodies SelectBodyMesh accepts; empty when the config doesn't use a fixed body set. */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API TArray<FName> GetBodyMeshNames() const;

	/**
	 * For scripts: selects a fixed body through SetFixedBodyMesh, adapting the face's neck to it, as one undoable edit.
	 * The fit takes seconds, so it runs on the next editor tick: the call returns a result to await, and other script
	 * edits on the character are refused until it completes. Raises a script error for an unknown body, while a sculpt
	 * drag is in progress, whose end would commit over the selection, or while another script edit is running; a failed
	 * or canceled fit completes the result with an error.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API UAsyncFunctionResultVoid* SelectBodyMesh(FName BodyMeshName);

	/**
	 * For scripts: the face regions by name, each at the position of its handle in the editor's Move tool. A region with no
	 * handle is not listed. Positions are in the character's space, in centimeters: X across the face, Y toward its front,
	 * Z up. MoveFaceRegion and BlendFace take the names.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API TMap<FName, FVector> GetFaceRegions() const;

	/**
	 * For scripts: moves a face region by Delta, in centimeters, as one undoable edit, as dragging its handle in the
	 * editor does: past the region's bounds the move eases to a stop. With bSymmetric, as with the editor's Symmetric
	 * Manipulation, the mirrored region is given this region's mirrored placement, even for a zero delta.
	 * Returns the regions as GetFaceRegions gives them. Raises a script error for an unknown region, a delta that is not
	 * finite or has a value beyond 10000 cm, while a sculpt drag is in progress, or while another script edit is running.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API TMap<FName, FVector> MoveFaceRegion(FName Region, const FVector& Delta, bool bSymmetric = true);

	/**
	 * For scripts: the face landmarks, the handles of the editor's Sculpt tool, by the ID of the head-mesh vertex each one
	 * is on, at that vertex's position in the character's space.
	 */
	UFUNCTION(meta = (PythonCallable, ScriptName = "GetFaceLandmarks"), Category = "MetaHuman|Sculpt")
	UE_API TMap<int32, FVector> ScriptGetFaceLandmarks() const;

	/**
	 * For scripts: the Count head-mesh vertices nearest Point, in the character's space, by vertex ID with their
	 * positions. Use it to choose where to add a landmark. Raises a script error for a count below 1 or a point that is
	 * not finite or has a value beyond 10000 cm.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API TMap<int32, FVector> GetFaceVerticesNear(const FVector& Point, int32 Count = 8) const;

	/**
	 * For scripts: moves the landmark on a head-mesh vertex by Delta, in centimeters, as one undoable edit, as dragging
	 * it in the editor does. The face follows only part of the delta: a landmark guides the face's shape rather than
	 * moving its vertex. With bSymmetric, the mirrored landmark moves too. Returns the landmarks as GetFaceLandmarks gives
	 * them. Raises a script error for a vertex that is not a landmark, a delta that is not finite or has a value beyond
	 * 10000 cm, while a sculpt drag is in progress, or while another script edit is running.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API TMap<int32, FVector> MoveFaceLandmark(int32 VertexId, const FVector& Delta, bool bSymmetric = true);

	/**
	 * For scripts: adds a landmark on the head-mesh vertex nearest Point, in the character's space, as one undoable edit.
	 * As a Ctrl-click in the editor does, it also adds one on the mirrored vertex, unless the vertex is on the face's
	 * center line. Returns the IDs of the vertices given landmarks, the nearest first. Raises a script error when the
	 * nearest vertex already has a landmark, for a point that is not finite or has a value beyond 10000 cm, while a sculpt
	 * drag is in progress, or while another script edit is running.
	 */
	UFUNCTION(meta = (PythonCallable, ScriptName = "AddFaceLandmark"), Category = "MetaHuman|Sculpt")
	UE_API TArray<int32> ScriptAddFaceLandmark(const FVector& Point);

	/**
	 * For scripts: removes the landmark on a head-mesh vertex, and the one on its mirrored vertex, as one undoable edit,
	 * as a Ctrl-click on it in the editor does. Returns the remaining landmarks as GetFaceLandmarks gives them. Raises a
	 * script error for a vertex that is not a landmark, while a sculpt drag is in progress, or while another script edit
	 * is running.
	 */
	UFUNCTION(meta = (PythonCallable, ScriptName = "RemoveFaceLandmark"), Category = "MetaHuman|Sculpt")
	UE_API TMap<int32, FVector> ScriptRemoveFaceLandmark(int32 VertexId);

	/**
	 * For scripts: gives the face the shape a new character has, fitted to the current body, as one undoable edit. The
	 * landmarks stay as they are. Returns the regions as GetFaceRegions gives them. Raises a script error while a sculpt
	 * drag is in progress or while another script edit is running.
	 */
	UFUNCTION(meta = (PythonCallable, ScriptName = "ResetFace"), Category = "MetaHuman|Sculpt")
	UE_API TMap<FName, FVector> ScriptResetFace();

	/**
	 * For scripts: blends the face toward other characters' faces, given as their saved edit states, as one undoable edit,
	 * as the editor's blend tool does.
	 * Strength, from 0 to 1, is how far the face goes: 0 leaves it as it is, and 1 gives it the sources' shape.
	 * Ratios has one finite value of 0 or more per source and shares the strength out between the sources: each source's weight
	 * is Strength * its ratio / the sum of the ratios, so the weights add up to Strength.
	 * Region names the one region to blend, which takes the sources' shape and its offset from the regions around it;
	 * leave it out to blend every region but the neck. Proportions and features blend together. A source's head scale is
	 * not blended, as in the editor.
	 * With bSymmetric, a one-region blend also blends the mirrored region; a blend of every region covers both sides
	 * either way. Returns the regions as GetFaceRegions gives them. Raises a script error for no sources, a ratio count
	 * that differs from the source count, a strength outside 0 to 1, a ratio that is negative or not finite, ratios that are all 0, a source
	 * with no stored face, one this character's face model cannot read or one stored in the older version-1 format, an
	 * unknown region, while a sculpt drag is in progress, or while another script edit is running.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API TMap<FName, FVector> BlendFace(
		const TArray<FMetaHumanSkelMeshToolEditState>& Sources,
		const TArray<float>& Ratios,
		float Strength,
		FName Region = NAME_None,
		bool bSymmetric = true);

	/** For scripts: the face skeletal mesh the tool edits. It is owned by the host and replaced when the face is rebuilt, so get it again after an edit. */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API USkeletalMesh* GetFaceMesh() const;

	/** For scripts: the body skeletal mesh the tool edits. It is owned by the host and replaced when the body is rebuilt, so get it again after an edit. */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API USkeletalMesh* GetBodyMesh() const;

	/**
	 * Commits the fixed-body selection and, when neck-adapt data exists, its adapted face state in one transaction.
	 * Invalidates the body target for host replacement.
	 */
	UE_API bool SetFixedBodyMesh(FName InBodyMeshName);

	/** True when the live BodyState is solver-backed: the identity models exist and carry a body model. */
	UE_API bool IsBodyModelValid() const;

	/** Creates a face mesh from the supplied reader. Returns null if construction fails; the caller supplies the outer and owns the UObject result. Editor/game thread only. */
	static USkeletalMesh* CreateFaceMeshFromDna(USkeleton* InSkeleton, TNotNull<UObject*> InOuter, const TSharedPtr<IDNAReader>& InDNAReader);
	/** Creates a body mesh from the supplied reader. Returns null if construction fails; the caller supplies the outer and owns the UObject result. Editor/game thread only. */
	static USkeletalMesh* CreateBodyMeshFromDna(USkeleton* InSkeleton, TNotNull<UObject*> InOuter, const TSharedPtr<IDNAReader>& InDNAReader);

	/** Creates a physics asset from the archetype and body state. Returns the created asset or null on failure; the result follows normal UObject ownership. Editor/game thread only. */
	UPhysicsAsset* CreatePhysicsAssetForCharacter(UPhysicsAsset* InArchetype, const FString& InCharacterName, TNotNull<UObject*> InOuter, const FBodyState& InBodyState) const;

	// =========================================================================
	// State access & queries (const; never broadcast)
	// =========================================================================

	/** Returns a shared reference to the live face state, not a copy. It is valid while held; this API is not thread-safe. */
	UE_API TSharedRef<const FFaceState> GetFaceState() const;
	/** Returns a shared reference to the live body state, not a copy. It is valid while held; this API is not thread-safe. */
	TSharedRef<const FBodyState> GetBodyState() const;
	/** Returns an independent copy of the live face state. Mutating the copy does not change the tool. */
	TSharedRef<FFaceState> CopyFaceState() const;
	/** Returns an independent copy of the live body state. Mutating the copy does not change the tool. */
	TSharedRef<FBodyState> CopyBodyState() const;
	/** Returns a shallow snapshot containing shared references to the current states. It does not copy either state. */
	FStateSnapshot SnapshotStates() const;
	/** Returns a const reference to the live face evaluation settings. The reference is owned by the tool and must not outlive it. */
	const FMetaHumanSkelMeshToolFaceEvaluationSettings& GetFaceEvaluationSettings() const;

	/** Returns evaluated face gizmo positions as a value array. */
	UE_API TArray<FVector3f> GetFaceGizmos() const;
	/** Writes the position bounds for one face gizmo. Bounds follow the underlying identity model; the reduction and expansion flags match the state API. */
	void GetFaceGizmoPositionBounds(int32 InGizmoIndex, FVector3f& OutMinPosition, FVector3f& OutMaxPosition, float InBBoxReduction, bool bInExpandToCurrent) const;
	/** Writes the rotation bounds for one face gizmo. */
	void GetFaceGizmoRotationBounds(int32 InGizmoIndex, FVector3f& OutMinRotation, FVector3f& OutMaxRotation, bool bInExpandToCurrent) const;
	/** Writes the scale bounds for one face gizmo. */
	void GetFaceGizmoScaleBounds(int32 InGizmoIndex, float& OutMinScale, float& OutMaxScale, bool bInExpandToCurrent) const;
	/** Returns true when the live face state has a landmark referring to InMeshVertexIndex. */
	UE_API bool HasFaceLandmark(int32 InMeshVertexIndex) const;
	/** Returns evaluated face landmark positions as a value array. */
	UE_API TArray<FVector3f> GetFaceLandmarks() const;
	/** Returns body gizmo positions as a value array. */
	TArray<FVector3f> GetBodyGizmos() const;
	/** Returns body constraints, optionally scaled with height, as a value array. */
	TArray<FMetaHumanCharacterBodyConstraint> GetBodyConstraints(bool bInScaleWithHeight) const;
	/** Writes current face model coefficients to OutCoefficients. */
	void GetFaceModelCoefficients(TArray<float>& OutCoefficients) const;
	/** Returns the current body global delta scale. */
	float GetBodyGlobalDeltaScale() const;

	/** Selects the face vertex under InRay, writes hit outputs, and returns its index or the underlying invalid index when no hit exists. */
	UE_API int32 SelectFaceVertex(const FRay& InRay, FVector& OutHitLocation, FVector& OutHitNormal) const;
	/** Selects the body vertex under InRay, writes hit outputs, and returns its index or the underlying invalid index when no hit exists. */
	int32 SelectBodyVertex(const FRay& InRay, FVector& OutHitLocation, FVector& OutHitNormal) const;

	/** Returns measurements; callers attach external user data separately. */
	TMap<FString, float> GetFaceAndBodyMeasurements() const;

	/** Writes debug autorigging data to InOutputPath. Failure behavior follows the underlying writer. Editor/game thread only. */
	void WriteDebugAutoriggingData(const FString& InOutputPath) const;

	// =========================================================================
	// Interactive editing (edit state-> reproduce mesh -> broadcast; MeshUpdated inside reproduce, StateChanged last)
	// =========================================================================

	/** Starts an interaction by snapshotting live face and body state. No transaction or delegate broadcast occurs. */
	UE_API void BeginInteraction();
	/** Ends an interaction, discards its snapshots, and commits dirty face/body states through the tool-owned transaction path. */
	UE_API void EndInteraction();
	/** Restores the interaction snapshots and updates attached meshes without a transaction or OnCommitted broadcast. Missing snapshots make this a no-op. */
	UE_API void CancelInteraction();

	/**
	 * Sets a gizmo position from InState, updates the target, marks face state dirty, and broadcasts its change.
	 * Returns evaluated gizmo positions; flags control bounds/symmetry. Editor/game thread only.
	 */
	UE_API TArray<FVector3f> SetFaceGizmoPosition(TSharedRef<const FFaceState> InState, int32 InGizmoIndex, const FVector3f& InPosition, bool bInSymmetric, bool bInEnforceBounds);

	/**
	 * Moves a gizmo by InDelta from its position in InStartState, as a drag does: past the gizmo's position bounds in
	 * InStartState the move eases to a stop rather than being clamped. Otherwise as SetFaceGizmoPosition. Does nothing for
	 * a region with no gizmo, and returns the current gizmo positions.
	 */
	UE_API TArray<FVector3f> TranslateFaceGizmo(
		TSharedRef<const FFaceState> InStartState,
		int32 InGizmoIndex,
		const FVector3f& InDelta,
		bool bInSymmetric);
	
	/**
	 * Sets a gizmo rotation from InState, updates the target, marks face state dirty, and broadcasts its change.
	 * Returns evaluated gizmo positions; flags control bounds/symmetry. Editor/game thread only.
	 */
	TArray<FVector3f> SetFaceGizmoRotation(TSharedRef<const FFaceState> InState, int32 InGizmoIndex, const FVector3f& InRotation, bool bInSymmetric, bool bInEnforceBounds);
	
	/**
	 * Sets a gizmo scale from InState, updates the target, marks face state dirty, and broadcasts its change.
	 * Returns evaluated gizmo positions; flags control bounds/symmetry. Editor/game thread only.
	 */
	TArray<FVector3f> SetFaceGizmoScale(TSharedRef<const FFaceState> InState, int32 InGizmoIndex, float InScale, bool bInSymmetric, bool bInEnforceBounds);

	/**
	 * Translates one landmark from InState, updates the target, marks face state dirty, and broadcasts its change.
	 * Returns evaluated landmark positions; the flag controls symmetry. Editor/game thread only.
	 */
	UE_API TArray<FVector3f> TranslateFaceLandmark(TSharedRef<const FFaceState> InState, int32 InLandmarkIndex, const FVector3f& InDelta, bool bInSymmetric);

	/**
	 * Translates indexed landmarks, updates the target, marks face state dirty, and broadcasts one face-state change.
	 * Reads matching index/delta arrays during the call. Editor/game thread only.
	 */
	void TranslateFaceLandmarks(const TArray<int32>& InLandmarkIndices, const TArray<FVector3f>& InDeltas);

	/**
	 * Adds a landmark for InMeshVertexIndex, marks face state dirty, and broadcasts its change without geometry updates or
	 * MeshUpdated.
	 * Returns all evaluated positions in index order for redraw and RemoveFaceLandmark/TranslateFaceLandmark.
	 */
	UE_API TArray<FVector3f> AddFaceLandmark(int32 InMeshVertexIndex);
	/**
	 * Removes InLandmarkIndex (0 through NumLandmarks-1), marks face state dirty, and broadcasts its change without geometry
	 * updates or MeshUpdated.
	 * Returns remaining evaluated positions in index order; refresh stored indices because later indices shift.
	 */
	UE_API TArray<FVector3f> RemoveFaceLandmark(int32 InLandmarkIndex);

	/** Replaces face model coefficients, updates the face mesh, marks face state dirty, and broadcasts a face state change. The input is read during the call. */
	void SetFaceModelCoefficients(const TArray<float>& InCoefficients);

	/**
	 * Blends supplied face states; success installs the result, updates the target, marks state dirty, and broadcasts.
	 * Failure keeps live state and returns current gizmo positions. Editor/game thread only.
	 */
	TArray<FVector3f> BlendFaceRegion(
		int32 InRegionIndex, 
		const TSharedPtr<const FFaceState>& InStartState, 
		const TArray<TSharedPtr<const FFaceState>>& InPresetStates, 
		TConstArrayView<float> InPresetWeights, 
		EBlendOptions InBlendOptions, 
		bool bInBlendSymmetrically);
	/**
	 * Blends supplied body states; success updates body/face, marks body state dirty, and broadcasts body then face changes.
	 * Returns current body gizmos. Editor/game thread only.
	 */
	TArray<FVector3f> BlendBodyRegion(
		int32 InRegionIndex, 
		EBodyBlendOptions InBodyBlendOptions, 
		const TSharedPtr<const FBodyState>& InStartState, 
		const TArray<TSharedPtr<const FBodyState>>& InPresetStates, 
		TConstArrayView<float> InPresetWeights);

	/**
	 * Reads InConstraints to replace body constraints, update body/face, mark body state dirty, and broadcast body then face
	 * changes.
	 * Editor/game thread only.
	 */
	void SetBodyConstraints(const TArray<FMetaHumanCharacterBodyConstraint>& InConstraints);
	/**
	 * Sets body global delta scale, updates body/face, marks body state dirty, and broadcasts body then face changes.
	 * Editor/game thread only.
	 */
	void SetBodyGlobalDeltaScale(float InDelta);

	/** Applies face evaluation settings, updates the face mesh, marks face state dirty, and broadcasts a face state change. The input is not retained. */
	void ApplyFaceEvaluationSettings(const FMetaHumanSkelMeshToolFaceEvaluationSettings& InFaceEvaluationSettings);
	/** Applies requested eyelash and teeth variants, updates the face mesh, marks face state dirty, and broadcasts a face state change. */
	void ApplyEyelashesAndTeethProperties(int32 InEyelashesVariantIndex, const FTeethVariantParams& InTeethParams, bool bInApplyEyelashes, bool bInApplyTeeth, ELodUpdateOption InLodUpdateOption);

	/** Resets the live face state, updates the face mesh, marks face state dirty, and broadcasts a face-state change. Editor/game thread only. */
	void ResetFace();
	/**
	 * Resets the live neck region and adapts it to the body with a neutral-pose update.
	 * Updates the face target, and broadcasts face changes. Editor/game thread only.
	 */
	void ResetFaceNeckRegion();
	/** Resets the live body state, updates body and dependent face meshes, marks body state dirty, and broadcasts body then face changes. Editor/game thread only. */
	void ResetParametricBody();
	/** Fits a non-blendable body to the compatibility body and updates dependent meshes. Returns true when applied and false when already blendable. */
	bool ParametricFitToCompatibilityBody();

	// =========================================================================
	// -- State-only variant setters (operate on a caller-supplied state; no tool state touched, no broadcast) --
	// =========================================================================

	/** Applies an eyelash variant to InOutFaceState only. The supplied state is mutated; the tool state and delegates are unchanged. */
	void SetEyelashesVariant(TSharedRef<FFaceState> InOutFaceState, int32 InVariantIndex) const;
	/** Applies teeth settings to InOutFaceState only. The supplied state is mutated; the tool state and delegates are unchanged. */
	void SetTeethVariant(TSharedRef<FFaceState> InOutFaceState, const FTeethVariantParams& InTeethParams) const;
	/** Applies the texture-index high-frequency variant to InOutFaceState only. The supplied state is mutated; the tool state and delegates are unchanged. */
	void SetHighFrequencyVariantFromTextureIndex(TSharedRef<FFaceState> InOutFaceState, int32 InFaceTextureIndex) const;

	// =========================================================================
	// State application, reproduces meshes, and broadcasts; commits persist into CommittedEditState.
	// =========================================================================

	/** Installs a copy of InState, updates the face mesh, and broadcasts a face state change. */
	void ApplyFaceState(TSharedRef<const FFaceState> InState);
	/**
	 * Copies InState, optionally evaluates its pose and returns debug transforms, and updates dependent meshes with
	 * InUpdateMode.
	 * Leaves input unchanged, marks body state dirty, and broadcasts body then face changes.
	 */
	void ApplyBodyState(const FBodyState& InState, EBodyMeshUpdateMode InUpdateMode, bool bInEvaluateBodyPose, TArray<FTransform>& OutDebugBoneTransforms);
	/** Applies InState only when the body mesh is state-driven. Otherwise it performs no mesh or state update. The input is not mutated. */
	void ApplyBodyStateIfMeshDriven(const FBodyState& InState, EBodyMeshUpdateMode InUpdateMode);

	// =========================================================================
	// Commit
	// =========================================================================

	/** Returns the committed serialized state by const reference. The reference belongs to the tool and must not outlive it. */
	UE_API const FEditState& GetCommittedState() const;

	/**
	 * Replaces the committed state with one the host holds, such as its asset's after something else edited the asset,
	 * and re-applies it as undo does. Uncommitted edits are discarded. Records no transaction and broadcasts no commit.
	 * Returns false, keeping the committed state, for a state that cannot be brought up to date.
	 */
	UE_API bool SetCommittedState(const FEditState& InState);

	/** True between BeginInteraction and EndInteraction or CancelInteraction, while a drag holds its own baseline. */
	UE_API bool IsInteracting() const;

	/** Sets the session label unlabeled commits use. An empty label selects the default per-commit labels. */
	UE_API void SetTransactionLabel(const FText& InLabel);

	/** The session label unlabeled commits use. Empty means the default per-commit labels apply. */
	UE_API const FText& GetTransactionLabel() const;

	/**
	* Re-adapts the face then commits it, clears both dirty flags, and broadcasts OnCommitted once; target sync flags stay 
	* unchanged. Unlike Commit(), a body serialization failure commits nothing.
	*/
	void CommitBodyStateAndAdaptFaceState();

	/**
	 * Commits through the session label: equivalent to Commit(GetTransactionLabel()).
	 */
	UE_API void Commit();

	/**
	 * Commits dirty face/body state in one transaction labeled InLabel.
	 * Clean state is a no-op. Body serialization failure can leave only the face committed.
	 */
	UE_API void Commit(const FText& InLabel);

	/**
	 * Restores committed state and updates solver-synced targets in place.
	 * Requests host replacement for DNA or unsynced targets in either body mode.
	 */
	void RevertToCommitted();

	//~Begin UCharacterEditToolBase interface
	/**
	 * Detaches targets and releases identity models so later undo cannot update released meshes.
	 * ReconcileAfterUndo calls ReconcileToCommittedState, which returns when models are absent.
	 */
	virtual void Shutdown() override;
	//~End UCharacterEditToolBase interface

	// =========================================================================
	// Import & Conform
	// =========================================================================

	/**
	 * Conforms the character to the supplied template meshes. Editor/game thread only.
	 */
	UE_API FConformFromTemplateResult ConformFromTemplate(const FConformFromTemplateParams& InParams);

	/**
	 * User-facing message for a failed conform or import; empty for Success.
	 */
	UE_API static FText GetImportErrorText(EImportErrorCode InErrorCode);

	/** Overrides the body mesh vertices in body state without fitting, leaving the head alone. Editor/game thread only. */
	UE_API EImportErrorCode ImportBodyMeshFromTemplate(const FConformFromTemplateParams& InParams);

	/** Overrides the body mesh joints in body state without fitting, leaving the head alone. Editor/game thread only. */
	UE_API EImportErrorCode ImportBodyJointsFromTemplate(const FConformFromTemplateParams& InParams);

	/** Fits the live face to the supplied face reader using the supplied options. Returns false when fitting fails; successful fitting updates meshes and state delegates. The reader is caller-owned. */
	bool FitToFaceDna(TSharedRef<IDNAReader> InFaceDna, const FFitToTargetOptions& InFitToTargetOptions);

	/** Fits the live body to the supplied body reader using InBodyFitOptions. Returns false when fitting fails; successful fitting updates dependent meshes and delegates. The reader is caller-owned. */
	bool FitToBodyDna(TSharedRef<IDNAReader> InBodyDna, EMetaHumanCharacterBodyFitOptions InBodyFitOptions);

	/** Conforms the body from vertices and joint rotations, optionally reposing or estimating joints. */
	bool ConformBody(const TArray<FVector3f>& InVertices, const TArray<FVector3f>& InJointRotations, bool bInRepose, bool bInEstimateJointsFromMesh);

	/** Conforms the head from target vertices. InTargetVertices must include the head, and each entry must match that part's LOD0 vertex count.*/
	bool ConformHead(const TMap<FName, TArray<FVector3f>>& InTargetVertices, const FFitToTargetOptions& InFitToTargetOptions);

	/** Applies imported body joints to the live body. False leaves it unchanged; read the result with GetBodyState(). */
	bool SetBodyJoints(const TArray<FVector3f>& InTranslations, const TArray<FVector3f>& InRotations, bool bInImportHelperJoints);

	/** Applies imported body vertices to the live body. False leaves it unchanged; read the result with GetBodyState(). */
	bool SetBodyMesh(const TArray<FVector3f>& InVertices, bool bInRepositionHelperJoints);

	/** Fits the body to the DNA in InEditState. False leaves it unchanged; read the result with GetBodyState(). */
	bool ParametricFitToDnaBody(const FEditState& InEditState);

	/** Applies a posed body-state buffer to the live body and fits the face from the posed vertices. Returns false when deserialization fails; the input buffer is read but not retained. */
	bool SetToTargetPosedState(const FSharedBuffer& InPosedBodyStateBuffer);

	/** Updates attached meshes for one conform iteration and writes debug bone transforms. Returns false when either mesh target is unavailable. */
	bool UpdateMeshesFromConformIteration(
		const FMetaHumanRigEvaluatedState& InBodyVerticesAndNormals,
		const FMetaHumanRigEvaluatedState& InFaceVerticesAndNormals,
		const TArray<FVector3f>& InJointPositions,
		const TArray<FRotator3f>& InJointRotations,
		TArray<FTransform>& OutDebugBoneTransforms);

	// =========================================================================
	// Conform helpers
	// =========================================================================

	// Builds conforming input data for the conform facade.
	EImportErrorCode GetDataForConforming(
		const FConformTemplateMeshes& InTemplateMeshes, 
		const FImportFromTemplateParams& InImportParams, 
		TMap<FName, TArray<FVector3f>>& OutVertices) const;

	/** Builds conforming vertices from body and optional head readers. Writes OutVertices and returns the underlying import status; failure leaves status to the delegated operation. Editor/game thread only. */
	EImportErrorCode GetMeshForBodyConforming(TSharedRef<IDNAReader> InBodyDna, TSharedPtr<IDNAReader> InHeadDna, TArray<FVector3f>& OutVertices) const;

	/** Builds head-part conforming vertices from InHeadDna, keyed by part name. Head is always extracted; InPartsToFit adds declared optional parts. */
	EImportErrorCode GetMeshForHeadConformingFromDna(TSharedRef<IDNAReader> InHeadDna, const TSet<FName>& InPartsToFit, TMap<FName, TArray<FVector3f>>& OutVertices) const;
	/** Builds conforming vertices from body and head template meshes, optionally matching by UVs. Writes OutVertices and returns the delegated import status. Editor/game thread only. */
	EImportErrorCode GetMeshForBodyConforming(UObject* InBodyTemplateMesh, UObject* InHeadTemplateMesh, bool bInMatchVerticesByUVs, TArray<FVector3f>& OutVertices) const;
	/** Builds conforming vertices through the float-vector overload, converts them to FVector values in OutVertices, and returns its status. OutVertices is reset before conversion. Editor/game thread only. */
	EImportErrorCode GetMeshForBodyConforming(UObject* InBodyTemplateMesh, UObject* InHeadTemplateMesh, bool bInMatchVerticesByUVs, TArray<FVector>& OutVertices) const;

	/** Extracts conforming joint translations and rotations from InBodyDna into the output arrays and returns the delegated import status. Editor/game thread only. */
	EImportErrorCode GetJointsForBodyConforming(TSharedRef<IDNAReader> InBodyDna, TArray<FVector3f>& OutJointWorldTranslations, TArray<FVector3f>& OutJointRotations) const;
	/** Extracts conforming joint translations and rotations from InSkelMesh into the output arrays and returns the delegated import status. The mesh is not owned by this function. Editor/game thread only. */
	EImportErrorCode GetJointsForBodyConforming(USkeletalMesh* InSkelMesh, TArray<FVector3f>& OutJointWorldTranslations, TArray<FVector3f>& OutJointRotations) const;
	/** Extracts joint data through the FVector3f overload, converts both outputs to FVector, resets them first, and returns its status. The mesh is not owned by this function. Editor/game thread only. */
	EImportErrorCode GetJointsForBodyConforming(USkeletalMesh* InSkelMesh, TArray<FVector>& OutJointWorldTranslations, TArray<FVector>& OutJointRotations) const;

	// =========================================================================
	// DNA
	// =========================================================================

	/** 
	 * Aligns face and body reader data using the current live face/body states and optional reference data. 
	 * Returns the delegated reader or an unset pointer when the underlying alignment cannot produce one; 
	 * inputs are shared, not retained, and the call is const but not thread-safe. 
	 */
	TSharedPtr<IDNAReader> AlignFaceDnaWithBody(
		const FIdentityModels& InIdentityModels, 
		TSharedPtr<IDNAReader> InFaceDna, 
		TSharedPtr<IDNAReader> InBodyDna, 
		TSharedPtr<IDNAReader> InFaceMeshReferenceDna, 
		bool bInUpdateDescendantFaceJoints) const;

	/**
	 * Serializes the current live face state onto InBaseDna and returns a shared reader result.
	 * The base reader is not modified in place or retained; an unset result indicates
	 * delegated conversion failure. This const query is not thread-safe.
	 */
	UE_API TSharedPtr<IDNAReader> GetFaceDNAFromState(TSharedPtr<IDNAReader> InBaseDna) const;
	
	/** 
	 * Serializes the current live body state onto InBaseDna and returns a shared reader result. 
	 * The base reader is not modified in place or retained; an unset result indicates 
	 * delegated conversion failure. This const query is not thread-safe. 
	 */
	TSharedPtr<IDNAReader> GetBodyDnaFromCurrentState(TSharedPtr<IDNAReader> InBaseDna) const;
	
	/** The committed face DNA. Null when the character has none or the buffer fails to parse. */
	TSharedPtr<IDNAReader> GetFaceDna() const;

	/** The committed body DNA. Null when the character has none or the buffer fails to parse. */
	TSharedPtr<IDNAReader> GetBodyDna() const;

	/**
	 * Transactionally commits compatible face DNA; without a valid parametric body model, returns false without changing state.
	 */
	bool CommitFaceDna(TSharedRef<IDNAReader> InFaceDna, bool bInUpdateDescendentFaceJoints);

	/** True when this build includes local autorigging; see FMetaHumanCharacterIdentity::IsAutoriggingAvailable. */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	static UE_API bool IsAutoriggingAvailable();

	/**
	 * True when Autorig can run: the build includes autorigging, the face is not rigged yet nor being sculpted, the tool is
	 * initialized with a fixed body, and the config's face identity model holds the required autorig data. Otherwise OutReason
	 * says why not.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API bool CanAutorig(FText& OutReason) const;

	/**
	 * Autorigs the face in one transaction: commits pending face edits, generates the full rig from the face state, blends the
	 * fixed body's neck weights into it and commits it as the face DNA, then asks the host to rebuild the face target.
	 * Returns false with OutError, when given, set if CanAutorig fails or a step fails.
	 */
	UE_API bool Autorig(const FMetaHumanRigOptions& InOptions = {}, FText* OutError = nullptr);

	/**
	 * For scripts: Autorig with Options. Generating the rig takes seconds, so it runs on the next editor tick: the call returns
	 * a result to await, and other script edits on the character are refused until it completes. The host rebuilds the face
	 * mesh from the rig, so get it again with GetFaceMesh. Raises a script error when Autorig cannot run, while a sculpt drag
	 * is in progress, or while another script edit is running; a failed or canceled autorig completes the result with an error.
	 */
	UFUNCTION(meta = (PythonCallable, ScriptName = "Autorig"), Category = "MetaHuman|Sculpt")
	UE_API UAsyncFunctionResultVoid* ScriptAutorig(const FMetaHumanRigOptions& Options);

	/** True when a face DNA (an autorig or an imported rig) is committed; it is dropped when the fixed body changes. */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API bool IsFaceRigged() const;

	/**
	 * For face DNA on a fixed body: returns a copy with the selected body's combined-mesh neck weights blended in and the seam
	 * snapped. Changes no state. Null when the body is not fixed, the DNA is incompatible, or the weights cannot be read.
	 */
	UE_API TSharedPtr<IDNAReader> MakeFixedBodyFaceDna(TSharedRef<IDNAReader> InFaceDna) const;

	/**
	 * Removes the committed face DNA in one transaction, together with pending face edits, so the face follows its state again and
	 * the host rebuilds the face target, so get the face mesh again with GetFaceMesh. Undo restores the rig. Returns false with OutError set,
	 * without changing state, when the face is not rigged, is being sculpted, another operation on the character is in flight, or its body
	 * context cannot be restored.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "MetaHuman|Sculpt")
	UE_API bool RemoveFaceRig(FText& OutError);

	/** Commits compatible body DNA into the tracked edit state and persists it transactionally. */
	bool CommitBodyDna(TSharedRef<IDNAReader> InBodyDna);

	/**
	 * Commits face DNA, then patches an attached joints-only target or requests replacement.
	 * Without a valid parametric body model, returns false without changing state or targets.
	 */
	bool ApplyFaceDna(TSharedRef<IDNAReader> InFaceDna, ELodUpdateOption InLodUpdateOption, bool bInUpdateDescendentFaceJoints);

	/** Commits body DNA and invalidates the body target SKM. */
	bool ApplyBodyDna(TSharedRef<IDNAReader> InBodyDna);

	/**
	 * In-place update of the attached body target from a reader compatible with the committed body
	 */
	bool ApplyBodyDnaToTarget(TSharedRef<IDNAReader> InBodyDna);

	/** Sets the live body type, updates dependent meshes using InUpdateMode, marks body state dirty, and broadcasts body then face state changes. */
	void SetMetaHumanBodyType(EMetaHumanBodyType InBodyType, EBodyMeshUpdateMode InUpdateMode);
	
	/** Writes current debug bone transforms to OutDebugBoneTransforms, or clears it when no body target is available. */
	void GetDebugBoneTransforms(TArray<FTransform>& OutDebugBoneTransforms) const;

	/** Updates InOutPhysicsAsset from the live body state. The asset is caller-owned and mutated in place. */
	void UpdatePhysicsAssetFromBodyState(TNotNull<UPhysicsAsset*> InOutPhysicsAsset) const;

	/** Applies caller-provided face and body ABP paths to the supplied meshes. */
	static void EnableSkeletalPostProcessing(USkeletalMesh* InFaceMesh, USkeletalMesh* InBodyMesh, const FSoftObjectPath& InFaceABP, const FSoftObjectPath& InBodyABP);
	/** Clears post-process animation blueprints on each non-null input mesh. Meshes remain caller-owned; null inputs are ignored. Editor/game thread only. */
	static void DisableSkeletalPostProcessing(USkeletalMesh* InFaceMesh, USkeletalMesh* InBodyMesh);

	/** Reads the editing CVar and selects the face-edit LOD update scope. */
	static ELodUpdateOption GetUpdateOptionForEditing();

protected:
	//~Begin UCharacterEditToolBase interface
	/**
	 * PostEditUndo calls ReconcileToCommittedState under bSuppressCommit.
	 * The base then fires OnCommitted, after reconciliation's sync flags and broadcasts.
	 */
	virtual void ReconcileAfterUndo() override;
	//~End UCharacterEditToolBase interface

private:

	/** Extracts mesh-head vertices and fits them through ConformHead. */
	EImportErrorCode ConformHeadFromTemplate(const FConformTemplateMeshes& InTemplateMeshes, const FImportFromTemplateParams& InImportParams);

	/** Body-conform vertices from mesh or DNA templates, with the head scattered in for the neck seam when set. */
	EImportErrorCode GatherBodyVerticesForConforming(const FConformFromTemplateParams& InParams, TArray<FVector3f>& OutVertices);

	struct FGeneratedTarget
	{
		TStrongObjectPtr<USkeletalMesh> Mesh;
		TSharedPtr<FDNAToSkelMeshMap> DnaMap;
	};

	/**
	 * Builds a body target from committed state/config; logs detected construction failures and returns a null mesh.
	 */
	FGeneratedTarget GenerateBodyTarget(const TSharedPtr<const FBodyState>& InCommittedBody) const;

	/**
	 * Builds a face target from committed state/config; logs failure and returns a null mesh.
	 */
	FGeneratedTarget GenerateFaceTarget(const TSharedPtr<const FFaceState>& InCommittedFace, const TSharedPtr<const FBodyState>& InCommittedBody) const;

	/**
	 * Fixed mode uses the selected catalog body, the mesh GenerateBodyTarget duplicates, filtered by combined-archetype joints;
	 * parametric mode uses BodyState neutral transforms keyed by body-archetype DNA.
	 * Otherwise returns an empty source, so UpdateBindPose does nothing.
	 */
	UE::MetaHuman::MeshOps::FFaceBindPoseSource MakeFaceBindPoseSource(const FBodyState& InBodyState) const;

	/**
	 * For a fixed-body face built from the face state (no committed face DNA), binds the face joints to the joints fitted with
	 * InFaceState and attaches that state's DNA, without moving vertices, so the face blinks and looks about its own eyes.
	 * Does nothing for other faces: a committed face DNA already sets the joints, and parametric faces keep their bind pose sync.
	 */
	void BindFaceJointsToState(USkeletalMesh* InFaceMesh, const TSharedPtr<FDNAToSkelMeshMap>& InOutFaceDnaMap, const FFaceState& InFaceState) const;

	/**
	 * Uses AdaptNeckState with the fixed combined mesh when neck-adapt data exists; otherwise uses FaceFromBodyCore with a
	 * valid body model.
	 * Returns the input unchanged when neither applies.
	 */
	TSharedRef<FFaceState> AdaptFaceStateToBody(const TSharedRef<FFaceState>& InFaceState, const FBodyState& InBodyState) const;

	/** Restores derived body evaluation inputs without fitting or baking the authored neck deltas again. */
	bool RestoreFaceBodyContext(FFaceState& InOutFace, const FBodyState& InBody, const FEditState& InEditState) const;

	/** Sets the weak face target view; marks it synchronized only when no DNA is committed and both mesh and map are supplied. DNA attachments remain solver-unsynced. */
	void SetFaceMeshTarget(USkeletalMesh* InFaceMesh, TSharedPtr<FDNAToSkelMeshMap> InFaceDnaMap);

	/** Sets the weak body target view; marks it synchronized only when no DNA is committed and both mesh and map are supplied. DNA attachments remain solver-unsynced. */
	void SetBodyMeshTarget(USkeletalMesh* InBodyMesh, TSharedPtr<FDNAToSkelMeshMap> InBodyDnaMap);

	/**
	 * Writes an already-adapted face state to its target and syncs its bind pose to the body; does not adapt or broadcast.
	 * Returns false without a mesh or map.
	 */
	bool ReproduceAdaptedFaceIntoTarget(const FFaceState& InAdaptedFaceState);

	/** Updates the face mesh and broadcasts MeshUpdated when a target is attached. */
	void ReproduceFace(const FMetaHumanRigEvaluatedState& InFaceEval, ELodUpdateOption InLodUpdateOption);

	/** Updates the body mesh and broadcasts MeshUpdated when a target is attached. */
	void ReproduceBody(const FMetaHumanRigEvaluatedState& InBodyEval, ELodUpdateOption InLodUpdateOption, bool bInUpdateDnaState);

	/**
	 * Parses committed face DNA to patch joints, skin weights, and DNA, then updates from live face state and broadcasts
	 * OnFaceMeshUpdated once.
	 * Skips absent targets/maps, absent or unreadable DNA, and DNA with blend shapes.
	 */
	void ApplyFaceDnaToTarget(ELodUpdateOption InLodUpdateOption);

	/**
	 * Derives face state through neck adaptation when NeckAdaptParams is set, otherwise through FaceFromBodyCore, then
	 * updates its target.
	 * ReproduceFaceAfterBody precedes OnFaceMeshUpdated(false); callers send applicable state events.
	 */
	void UpdateFaceFromBody(ELodUpdateOption InLodUpdateOption, bool bInUpdateNeutral);

	/**
	 * Requires NeckAdaptParams; resolves its combined head/body mesh or logs and returns null. Callers must skip adaptation
	 * on failure.
	 */
	USkeletalMesh* ResolveNeckAdaptCombinedMesh() const;

	/** Fills MissingAutorigDataFiles from Config, and logs once why Autorig can never run for this tool, if it cannot. */
	void CacheMissingAutorigDataFiles(FName InToolName);

	/**
	 * Requires NeckAdaptParams. Snapshots InCombinedMesh for neck adaptation in InFaceState's orientation, or returns unset when
	 * there is no mesh or combined archetype DNA, or the snapshot is empty. Callers must skip adaptation then.
	 */
	TOptional<UE::MetaHuman::MeshOps::FNeckAdaptInputs> MakeNeckAdaptInputs(USkeletalMesh* InCombinedMesh, const FFaceState& InFaceState) const;

	/**
	 * Undo/revert restores state and fixed-body context, then updates synced targets; changed selections, DNA (including A
	 * to B), or unsynced targets (including DNA to state) need host replacement.
	 * Marks both targets before callbacks and invalidates once only when needed.
	 */
	void ReconcileToCommittedState();

	/** Config-derived environment: everything except the identity states and DNA. */
	bool InitFromConfig(const FInitParams& InParams, FEditState& InOutEditState);

	/**
	 * Initializes live states and writes default or upgraded identity-state buffers back to InOutEditState when needed.
	 */
	bool InitIdentityStates(FEditState& InOutEditState, const FInitExtensionParams& InExtensions);

	/**
	 * InitIdentityStates without installing the states: builds them from InOutEditState, migrating a version-1 face and
	 * adapting a default or migrated one, and writes default or upgraded buffers back to InOutEditState.
	 */
	bool NormalizeIdentityStates(
		FEditState& InOutEditState,
		const FInitExtensionParams& InExtensions,
		TSharedPtr<FFaceState>& OutFaceState,
		TSharedPtr<FBodyState>& OutBodyState) const;

	/**
	 * Creates states from saved data or empty-buffer defaults without installing them.
	 * Callers migrate v1 states and adapt default faces.
	 */
	bool MaterializeStatesFromEditState(
		const FEditState& InEditState,
		const FInitExtensionParams& InExtensions,
		TSharedPtr<FFaceState>& OutFaceState,
		TSharedPtr<FBodyState>& OutBodyState) const;

	/** Reads the attached weak target references. */
	USkeletalMesh* GetFaceMeshTarget() const;
	USkeletalMesh* GetBodyMeshTarget() const;
	TSharedPtr<FDNAToSkelMeshMap> GetFaceDnaMap() const;
	TSharedPtr<FDNAToSkelMeshMap> GetBodyDnaMap() const;

	/**
	 * Generates the full rig DNA from the face state, loading the autorig data from the config's face identity model on first use.
	 * Null on failure.
	 */
	TSharedPtr<IDNAReader> GenerateFullRigFaceDna(const FMetaHumanRigOptions& InOptions);

private:

#if WITH_DEV_AUTOMATION_TESTS
	friend class FMetaHumanSkeletalMeshEditToolSpec;
#endif

	/**
	 * Runs InEdit on the next editor tick, for script edits that take seconds, and returns a result to await. InOperation is held
	 * until the edit lands, fails or is canceled, so other script edits on the character wait for it. InEdit returns an error,
	 * empty on success; it does not run if the tool stops editing the character or a sculpt drag starts first.
	 */
	UAsyncFunctionResultVoid* RunScriptEditOnNextTick(FCharacterEditOperation&& InOperation, const FString& InOperationName, TFunction<FString()>&& InEdit);

	/** The deferred half of RunScriptEditOnNextTick: runs the pending edit and completes InResult. */
	void RunPendingScriptEdit(TNotNull<UAsyncFunctionResultVoid*> InResult);

	/** Fails a pending script edit and frees the asset for other script edits, for Shutdown. */
	void CancelPendingScriptEdit();

	/** Starts a script face edit; raises a script error and returns an unacquired operation during a sculpt drag. */
	FCharacterEditOperation BeginScriptFaceEdit(const FString& InOperationName) const;

	/**
	 * The face model's regions that have a gizmo, each name with its gizmo index, in gizmo order. Regions with no gizmo
	 * are left out, so a position in this list is not a gizmo index.
	 */
	TArray<TPair<FName, int32>> GetFaceRegionGizmos() const;

	/** The gizmo index of InRegion; raises a script error and returns INDEX_NONE for an unknown region. */
	int32 FindScriptFaceRegion(const FString& InOperationName, FName InRegion) const;

	/** The landmark index on InVertexId; raises a script error and returns INDEX_NONE when it has no landmark. */
	int32 FindScriptFaceLandmark(const FString& InOperationName, int32 InVertexId) const;

	/**
	 * The face of a blend source: its stored face read with this tool's face model. A blend reads only the face's
	 * shape, so the source's body context and variants are left out. Null when the face cannot be read.
	 */
	TSharedPtr<FFaceState> MakeBlendSourceFaceState(const FEditState& InSource) const;

	TMap<FName, FVector> MakeScriptFaceRegions() const;
	TMap<int32, FVector> MakeScriptFaceLandmarks() const;

	/** Holds the edited asset's lock from a deferred script edit (SelectBodyMesh, Autorig) until it lands, fails or is canceled. */
	FCharacterEditOperation PendingScriptEditOperation;

	/** Not a UPROPERTY: the ticker keeps the pending result alive, and undo must not record it. */
	TWeakObjectPtr<UAsyncFunctionResultVoid> PendingScriptEditResult;

	/** The pending script edit's name, for its errors. */
	FString PendingScriptEditName;

	/** The pending script edit; returns an error, empty on success. */
	TFunction<FString()> PendingScriptEdit;

	TSharedPtr<FIdentityModels> IdentityModels;

	/** Identity configuration used to resolve fixed body selections. */
	UPROPERTY(VisibleInstanceOnly, Category = "Debug")
	TObjectPtr<const UMetaHumanSkeletalMeshEditToolConfig> Config;

	/**
	 * Required autorig data files missing from the config's face identity model (empty when all are present, or when the build
	 * has no autorigging). Set once in Initialize so the per-frame toolbar query does not rebuild the archive's file table.
	 */
	TArray<FString> MissingAutorigDataFiles;

	// Outer for the meshes this tool generates, from Initialize.
	UPROPERTY(VisibleInstanceOnly, Category = "Debug")
	TObjectPtr<UObject> OuterForGeneratedAssets;

	// Prefix for the names of the DNA copied into generated meshes, from Initialize.
	UPROPERTY(VisibleInstanceOnly, Category = "Debug")
	FString GeneratedAssetNamePrefix;

	// Last committed state
	UPROPERTY(VisibleInstanceOnly, Category = "Debug")
	FMetaHumanSkelMeshToolEditState CommittedEditState;
	
	// Live state
	TSharedRef<FFaceState> FaceState;
	TSharedRef<FBodyState> BodyState;
	FMetaHumanSkelMeshToolFaceEvaluationSettings FaceEvaluationSettings;

	/** Extensions retained for creating states during target generation. */
	FInitExtensionParams Extensions;

	// Interaction helpers
	TSharedPtr<FFaceState> InteractionFaceSnapshot;   // live snapshot at BeginInteraction (drag baseline)
	TSharedPtr<FBodyState> InteractionBodySnapshot;
	bool bFaceDirtySinceCommit = false;               // cheap no-op-commit gate (no byte compare per drag)
	bool bBodyDirtySinceCommit = false;

	/** Weak view of one attached target. The host-owned target set keeps the UObject alive. */
	struct FMetaHumanSkelMeshEditTarget
	{
		TWeakObjectPtr<USkeletalMesh> Mesh;
		TWeakPtr<FDNAToSkelMeshMap> DnaMap;
		// Eligible for solver reproduction, not an assertion that a DNA build is incomplete.
		bool bSyncedToActiveState = false;
	};

	FMetaHumanSkelMeshEditTarget FaceTarget;
	FMetaHumanSkelMeshEditTarget BodyTarget;

	// Merged head+body mesh used for fast outfit resizing while editing (LOD0 only).
	UPROPERTY(Transient, NonTransactional, VisibleInstanceOnly, Category = "Debug")
	TObjectPtr<USkeletalMesh> PreviewMergedHeadAndBodyMesh;

	// Non-reflected companion mapping for PreviewMergedHeadAndBodyMesh; the same live-edit invariant applies.
	UE::MetaHuman::FMergedMeshMapping PreviewMergedMeshMapping;

	// Combined mesh corresponding to the current fixed body selection.
	UPROPERTY(NonTransactional, VisibleInstanceOnly, Category = "Debug")
	TObjectPtr<USkeletalMesh> FixedBodyCombinedMesh;

	// Catalog body mesh of the current fixed body selection: the face's shared joints are aligned to it.
	UPROPERTY(NonTransactional, VisibleInstanceOnly, Category = "Debug")
	TObjectPtr<USkeletalMesh> FixedBodyMesh;

	// Nontransactional observation for reconciliation; CommittedEditState owns the selection.
	FName LastMaterializedFixedBodyName = NAME_None;

	// Set -> face-from-body runs the neck-adapt algorithm; unset -> state-driven.
	TOptional<FMetaHumanSkelMeshToolNeckAdaptParams> NeckAdaptParams;
};

#undef UE_API
