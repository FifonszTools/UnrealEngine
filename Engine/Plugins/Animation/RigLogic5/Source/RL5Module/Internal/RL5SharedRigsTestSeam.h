// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "CoreMinimal.h"
#include "AnimNode_RL5.h"
#include "AnimNode_RL5Binding.h"
#include "Misc/Optional.h"
#include "RL5MeshMapping.h"
#include "RL5Residency.h"
#include "RL5SharedRig.h"
#include "Tasks/Task.h"
#include "Templates/SharedPointer.h"

#include <riglogic5/riglogic/CompiledUnits.h>

class FDNA3LockedImage;
class FRL5RigInstance;
class FRL5RigLogic;
class UDNA3Asset;
class URL5SharedRigs;

// The tests' way to what the engine's broadcasts reach in URL5SharedRigs and to the moves only a frame end may
// make: every handle it hands out is MakeFrameEnd's, under the same count of worlds inside their tick.
struct RL5MODULE_API FRL5SharedRigsTestSeam
{
	static uint32 GetNumPlanCallsOnTheGameThread(const FRL5RigLogic& Rig);
	static uint32 GetNumMappingsCreatedOnTheGameThread(const FRL5RigLogic& Rig);
	// Shared by the rig and what its release hands: read behind FRL5Residency::WaitForReleases.
	static TSharedRef<const FRL5ReleaseCounts> GetTestRecord(const FRL5SharedRig& Rig);
	static const FRL5Residency::FStepRecord& GetStepRecord(const FRL5Residency& Residency);
	// The asset's rig as a caller that is no node takes it: mesh LOD 0 told, the task and its reads waited for and taken (a
	// streamed image advanced until it moves no more: an arrival completes at a frame's end, not here). Blocks; an empty
	// record for an asset that hands out no image.
	static FRL5RigResult TakeRig(URL5SharedRigs& Rigs, UDNA3Asset& Asset);
	// URL5SharedRigs::GetResidency as a build without the editor asks it: no running platform names a floating point type.
	static TSharedPtr<FRL5Residency> GetResidencyWithoutAnEditor(URL5SharedRigs& Rigs, UDNA3Asset& Asset);
	// FRL5Residency::Advance of every residency with no FRL5FrameEnd, so no rig that stands changes, and the end of the
	// ones pending release that are due.
	static void Advance(URL5SharedRigs& Rigs, double NowSeconds);
	static const FRL5RigInstance* GetRigInstance(const FAnimNode_RL5& Node);
	static bool HasBinding(const FAnimNode_RL5& Node);
	// The streaming state the node's binds read in place of its mesh's, unset: the mesh's again. False for a node with no
	// binding. Called on a value of the seam: FRL5SharedRigsTestSeam().SetStreamingState(Node, State).
	bool SetStreamingState(FAnimNode_RL5& Node, TOptional<FRL5MeshStreamingState> State) const;
	static FAnimNode_RL5::FBinding::FEvaluationRecord GetEvaluationRecord(const FAnimNode_RL5& Node);
	static const FRL5MeshMappingSummary& GetSummary(const FRL5MeshMapping& Mapping);
	static const FRL5MeshMapping::FIndexedCurve& GetControlCurves(const FRL5MeshMapping& Mapping);
	static const FRL5MeshMapping::FIndexedCurve& GetMaskCurves(const FRL5MeshMapping& Mapping);
	// What a node's Bind or evaluation lets go of Rig's.
	static void LetGo(const FRL5SharedRig& Rig, TSharedPtr<const FRL5MeshCapture>&& Mesh, TSharedPtr<const FRL5MeshMapping>&& Mapping);
	static uint32 GetBindGeneration(const FRL5Residency& Residency);
	// The frame's end of one residency: its Advance, then the frame end's own step, OnEndFrame, as
	// URL5SharedRigs::AdvanceFrameEnd makes them; whether the Advance moved. An Advance alone leaves the frame's telling
	// standing.
	static bool EndFrame(FRL5Residency& Residency, double NowSeconds, const FRL5FrameEnd* FrameEnd = nullptr);
	// The frame end's own step alone, as URL5SharedRigs::AdvanceFrameEnd takes it behind its walk.
	static void OnEndFrame(FRL5Residency& Residency, double NowSeconds);
	// The last Advance's sample: the finest mesh LOD in use, INDEX_NONE where none is.
	static int32 GetFinestLODAlive(const FRL5Residency& Residency);
	static int32 GetNumComponents(const FRL5Residency& Residency);
	static TArray<TWeakPtr<const FRL5MeshCapture>> GetClaimedCaptures(const FRL5Residency& Residency);
	static bool IsRigTaken(const FRL5Residency& Residency);
	static EDNA3ResidencyPolicy GetPolicy(const FRL5Residency& Residency);
	static EDNA3EvictionPolicy GetEviction(const FRL5Residency& Residency);
	static rl5::UnitRepresentation GetRepresentation(const FRL5Residency& Residency);
	// What the residency's release and destruction run on an ended task's result, under FrameEnd (null: none).
	static void ReleaseCompletedTask(FRL5Residency& Residency, const FRL5FrameEnd* FrameEnd);
	static int32 GetNumLiveHolders(const FRL5SharedRig& Rig);
	static TOptional<FRL5FrameEnd> MakeFrameEnd(const URL5SharedRigs& Rigs);
	static void AdvanceFrameEnd(URL5SharedRigs& Rigs, double NowSeconds);
	static void OnEndFrame(URL5SharedRigs& Rigs);
	static void OnWorldTickStart(URL5SharedRigs& Rigs);
	static void OnWorldTickEnd(URL5SharedRigs& Rigs);
	static FRL5RigLogic* GetRigLogic(FRL5Residency& Residency, const FRL5FrameEnd& FrameEnd);
	// Of every live holder of the rig.
	static bool LaunchMapPass(FRL5Residency& Residency, uint32 FirstLOD);
	static const FRL5RigNames* GetNames(const FRL5SharedRig& Rig);
	// The rig's non-const face in any state of its residency: a test acting as another arrival's sync point.
	static FRL5RigLogic& GetRigLogicOf(FRL5Residency& Residency, const FRL5FrameEnd& FrameEnd);
	static uint32 GetNumResidencyLookups(const URL5SharedRigs& Rigs);
	static uint32 GetNumTaskWaitsOnTheGameThread(const FRL5Residency& Residency);
	// Its fetches issued on a worker, as a cooked game's are; in the editor they are issued on the game thread.
	static void IssueOnAWorker(FRL5Residency& Residency);
	// The next launch's first task held until Held is triggered: the issue of its fetch, or the task itself where it
	// fetches nothing.
	static void HoldTheNextLaunch(FRL5Residency& Residency, const UE::Tasks::FTaskEvent& Held);
	// Returns once the last issue task launched has ended, polled alone - a wait may run it on the game thread -: what its
	// byte source recorded is the game thread's from then. Thirty seconds at most.
	static void WaitForTheIssue(const FRL5Residency& Residency);
	// The locked image the residency's ended task hands back, read ahead of the take: an ended task's result is the game
	// thread's. Between a task behind a fetch and its take no other locked image is to be had.
	static const FDNA3LockedImage& GetLockedOfTheEndedTask(FRL5Residency& Residency);
	// The arrival the residency's ended task hands back, read as its locked image is; null for a task of no arrival.
	static const FRL5ResidencyUpdate* GetArrivalOfTheEndedTask(FRL5Residency& Residency);
	// The bound node's mapping replaced by a copy whose joints at the node's rig LOD Rewrite rewrites, its pose stale: the
	// next evaluation caches its pose from the copy. A Base past the rig's values is the one state the cached pose's guard
	// refuses. False for a node holding no mapping or none at its rig LOD.
	static bool RewriteTheBoundJoints(FAnimNode_RL5& Node, TFunctionRef<void(TArray<FRL5JointMapping>& Joints)> Rewrite);
#if WITH_EDITOR
	// What Deinitialize and Initialize do to the module's compiling manager; a test that lets go of it takes it again
	// ahead of its end.
	static void LetGoOfCompilingManager(URL5SharedRigs& Rigs);
	static void TakeCompilingManager(URL5SharedRigs& Rigs);
#endif
};

#endif
