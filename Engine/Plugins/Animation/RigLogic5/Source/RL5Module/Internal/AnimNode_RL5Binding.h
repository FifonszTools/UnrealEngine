// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "AnimNode_RL5.h"
#include "BoneIndices.h"
#include "HAL/PlatformTime.h"
#include "Misc/Optional.h"
#include "RL5KeptAlive.h"
#include "RL5MeshMapping.h"
#include "RL5RigInstance.h"
#include "RL5SharedRig.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectKey.h"

#include <riglogic5/types/Status.h>

class FRL5Residency;
class UAnimInstance;
class UDNA3Asset;
class USkeletalMesh;
struct FAnimInstanceProxy;
struct FBoneContainer;

// What a node holds of the rig it is bound to: the shared rig, the mesh's mapping, its own instance, and the outcome
// of its last bind.
struct FAnimNode_RL5::FBinding
{
	// A joint of the current LOD's mapping on a bone of the required-bones set, as the pose's write or read takes it: its
	// first Transform slot and its Written or Read attributes.
	struct FPoseJoint
	{
		FCompactPoseBoneIndex Bone;
		rl5::Slot Base;
		uint16 Attributes;
	};
	static_assert(sizeof(FPoseJoint) == 8, "the pose's write reads one 8-byte entry a joint");

	// What a bind read its outcome from. No bind returns on a default key: it is not bNoResidency and names no residency.
	struct FBindKey
	{
		// The inputs a bind reads ahead of its fast returns; Asset and the generations are read through the key itself.
		bool HasTheInputsOf(const FBindKey& Other) const
		{
			return Mesh == Other.Mesh && MeshLOD.Value == Other.MeshLOD.Value && Threshold == Other.Threshold && bMeshLODIsReal == Other.bMeshLODIsReal;
		}

		TObjectKey<USkeletalMesh> Mesh;
		TObjectKey<const UDNA3Asset> Asset;
		uint32 ImageGeneration = 0;
		FRL5MeshLOD MeshLOD;
		int32 Threshold = INDEX_NONE;
		bool bMeshLODIsReal = false;
		bool bNoResidency = false;
		TWeakPtr<FRL5Residency> Residency;
		uint32 Generation = 0;
	};

	// Why the node is bound to no rig. None while it is bound to one.
	enum class EPassThrough : uint8
	{
		None,
		NoMesh,
		NoUserData,
		NoAsset,
		NoSharedRigs,
		// The asset hands out no image, or the residency's gate refused the units its fetch brought.
		ImageRefused,
		// OutcomeMeshLOD was past LODThreshold for longer than the eviction delay.
		PastLODThreshold,
		// The units of a streamed image are fetched, or the residency's task makes the rig.
		ImagePending,
		// The mesh's mapping is made on the residency's task.
		MappingPending,
		ImageNotFetched,
		// RigResult is the refusal.
		RigRefused,
		// FRL5PublishedMapping::IsSkeletonInRigFrame says no.
		SkeletonRefused,
		// FRL5PublishedMapping::bNoNames: no names map the mesh.
		NoNames,
	};

	// The time and number of the steps a test measures, each summed since the binding was made.
	struct FEvaluationRecord
	{
		double CreateSeconds = 0.0;
		double RebindSeconds = 0.0;
		double CachePoseSeconds = 0.0;
		double SwapSeconds = 0.0;
		// The stages of an evaluation that wrote its outputs; one that retries at a resident LOD adds both fills and calls.
		double ReadInputsSeconds = 0.0;
		double EvaluateRigSeconds = 0.0;
		double WritePoseSeconds = 0.0;
		double WriteCurvesSeconds = 0.0;
		uint32 NumCreates = 0;
		uint32 NumRebinds = 0;
		uint32 NumCachePoses = 0;
		uint32 NumSwaps = 0;
		// The evaluations that wrote their outputs, and what they wrote.
		uint32 NumEvaluations = 0;
		uint64 NumWrittenJoints = 0;
		uint64 NumWrittenMorphTargetCurves = 0;
		uint64 NumWrittenAnimatedMapCurves = 0;
	};

	// What a node destroyed while bound lets go of, as its release does.
	~FBinding();

	// Game thread: follows the mesh, its asset, the asset's residency and its rig, and tells the residency the mesh LOD
	// in use once an update finds it real, by LODToTellOf; a Compare bind is the anim instance's initialization's, which
	// tells none.
	// Compare also compares the mesh's names and reference rotations with the mapping's.
	// A steady frame - an update's bind on an unchanged key - compares the mesh, its LOD and whether it is real, the
	// threshold, the holder's capture against the mesh (skeleton, bone and morph target counts), the asset's image
	// generation and the residency's bind generation, then tells; it reads no user data. User data added, removed or
	// replaced on a live mesh, with no initialization and no LOD change, is found by the bind behind the next CacheBones
	// or initialization, as the legacy node finds it.
	void Bind(const UAnimInstance* AnimInstance, ERL5NameCheck NameCheck, int32 Threshold);
	// Game thread: Mesh's streaming state, unset where the engine holds none valid; TestStreamingState where a test set it.
	TOptional<FRL5MeshStreamingState> GetStreamingState(const USkeletalMesh& Mesh) const;
	// The updating thread, past the threshold behind the eviction delay: drops the instance, the rig and the mapping.
	void ReleaseBinding(const FAnimInstanceProxy* Proxy);
	// Whether LastEvaluatedSeconds is older than the eviction delay at NowSeconds. Past the threshold the update reads the
	// clock itself: no bind runs there to copy one, and the update is not the evaluation.
	bool HasOutlivedEvictionDelay(double NowSeconds) const;
	// Hands Holder's capture and mapping, where they are not Keep's, to the release, which ends the last references off
	// the thread that lets them go: a bind's, an update's past the threshold, or the one that destroys the node, which the
	// engine picks.
	void LetGo(const FRL5PublishedMapping& Keep);
	void ApplyOutcome(FRL5MeshLOD MeshLOD, FName MeshName, const TSharedPtr<FRL5SharedRig>& NewRig, const FRL5PublishedMapping& NewHolder,
		EPassThrough NewPassThrough, const rl5::Result& NewRigResult);
	void LogOutcome(int32 Threshold) const;
	// RigLOD, the mapping's LOD of MeshLOD and no finer than EvictedBelowLOD, and its joints on RequiredBones. The highest
	// Transform slot of the joints listed, INDEX_NONE where none is. From the node's CacheBones and its evaluation, which the
	// engine runs one at a time on a node: no evaluation reads the lists while they are made.
	int32 CacheBoneIndices(const FBoneContainer& RequiredBones, FRL5MeshLOD MeshLOD);
	// The one guard of the evaluation's joint reads: the listed joints' highest slot inside the rig's Transform values and
	// its lane 0 address inside the instance's. False behind it, or behind an instance's refusal of the LOD, a defect each:
	// the pose stays stale.
	bool CachePose(FAnimInstanceProxy* Proxy);
	bool IsBound() const;
	// The instance of a bound binding, called where it holds none: the one place it is made, from the one call in the
	// evaluation.
	void MakeInstance();
	FString DescribePassThrough(FRL5MeshLOD MeshLOD, int32 Threshold) const;
	// Every joint with a written attribute at one of the mapping's rig LODs, on the required bones of the pose or not.
	FString DescribeOutputs(FRL5RigLOD LOD) const;

	template <typename FWrite>
	void ForTestRecord(FWrite&& Write)
	{
#if WITH_DEV_AUTOMATION_TESTS
		Write(TestRecord);
#else
		(void)Write;
#endif
	}

	// The cycles a step the test record times starts at; 0 where no record is kept.
	uint64 StartTestClock()
	{
		uint64 Cycles = 0;
		ForTestRecord([&Cycles](FEvaluationRecord&) { Cycles = FPlatformTime::Cycles64(); });
		return Cycles;
	}

	FBindKey BindKey;
	FRL5MeshLOD OutcomeMeshLOD;
	FName OutcomeMeshName;
	TSharedPtr<FRL5SharedRig> Rig;
	// The mesh's holder as the last bind took it from Rig: its mapping is the one copy an evaluation reads.
	FRL5PublishedMapping Holder;
	// Made by the first evaluation behind a bind, never by a bind: the game thread makes no instance, and a steady
	// evaluation allocates nothing.
	TUniquePtr<FRL5RigInstance> Instance;
	// The written joints in passes: a bone's first joint in the first pass, its second in the next, and so on, each pass
	// ordered by Attributes. The write runs in runs of one mask, and a bone two joints write takes them in the mapping's
	// order, so the pose is the mapping's order's.
	TArray<FPoseJoint> Outputs;
	// In the mapping's order.
	TArray<FPoseJoint> Inputs;
	// CacheBoneIndices' scratch, kept so a stale pose's cache allocates nothing once grown. By compact bone: its written
	// joints met so far, the pass of the next one.
	TArray<int32> NumWrittenOnBone;
	// A written joint keyed by its pass above its mask.
	TArray<TPair<uint64, FPoseJoint>> OrderedOutputs;
	FRL5RigLOD RigLOD;
	// The first rig LOD the rig held resident where an evaluation found RigLOD retired; 0 otherwise.
	FRL5RigLOD EvictedBelowLOD;
	EPassThrough PassThrough = EPassThrough::None;
	rl5::Result RigResult;
	bool bPoseStale = true;
	// Whether the binding's binds tell the residency the mesh LOD: none is told before an update finds it real.
	bool bMeshLODIsReal = false;
	// Whether an earlier update found the mesh LOD measured by a render beside a LOD Sync's forced LOD.
	bool bMeshLODMeasured = false;
	bool bOutcomeLogged = true;
	bool bAdditiveLogged = false;
	// FPlatformTime's seconds at the last bind; an evaluation copies it, reading no clock.
	double BindSeconds = 0.0;
	// BindSeconds as the bind that took the rig, or the last evaluation within the threshold, copied it.
	double LastEvaluatedSeconds = 0.0;
	// a.RigLogic5.ResidencyEvictionDelay as the last bind read it: a change reaches the node at its next bind within the
	// threshold.
	float EvictionDelaySeconds = 0.0f;
#if WITH_DEV_AUTOMATION_TESTS
	FEvaluationRecord TestRecord;
	TOptional<FRL5MeshStreamingState> TestStreamingState;
#endif
};
