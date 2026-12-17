// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RL5SharedRigsTestSeam.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "DNA3Asset.h"
#include "DNA3Image.h"
#include "Engine/EngineBaseTypes.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "RL5RigInstance.h"
#include "RL5RigLogic.h"

uint32 FRL5SharedRigsTestSeam::GetNumPlanCallsOnTheGameThread(const FRL5RigLogic& Rig)
{
	return Rig.TestRecord.NumPlanCallsOnTheGameThread;
}

uint32 FRL5SharedRigsTestSeam::GetNumMappingsCreatedOnTheGameThread(const FRL5RigLogic& Rig)
{
	return Rig.TestRecord.NumMappingsCreatedOnTheGameThread;
}

TSharedRef<const FRL5ReleaseCounts> FRL5SharedRigsTestSeam::GetTestRecord(const FRL5SharedRig& Rig)
{
	return Rig.TestRecord;
}

const FRL5Residency::FStepRecord& FRL5SharedRigsTestSeam::GetStepRecord(const FRL5Residency& Residency)
{
	return Residency.TestRecord;
}

FRL5RigResult FRL5SharedRigsTestSeam::TakeRig(URL5SharedRigs& Rigs, UDNA3Asset& Asset)
{
	const TSharedPtr<FRL5Residency> Residency = Rigs.GetResidency(Asset);
	if (!Residency.IsValid())
	{
		return FRL5RigResult();
	}
	Residency->KeepAlive(FRL5MeshLOD{0});
	const double NowSeconds = FPlatformTime::Seconds();
	if (Residency->GetImage()->IsStreamed())
	{
		do
		{
			Residency->WaitForTask();
		}
		while (Residency->Advance(NowSeconds));
	}
	else
	{
		Residency->WaitForTask();
		Residency->TakeCompletedTask(NowSeconds, nullptr);
	}
	return Residency->TakeRig();
}

TSharedPtr<FRL5Residency> FRL5SharedRigsTestSeam::GetResidencyWithoutAnEditor(URL5SharedRigs& Rigs, UDNA3Asset& Asset)
{
	return Rigs.GetResidency(Asset, nullptr);
}

void FRL5SharedRigsTestSeam::Advance(URL5SharedRigs& Rigs, double NowSeconds)
{
	Rigs.AdvanceResidencies(NowSeconds, nullptr);
}

const FRL5RigInstance* FRL5SharedRigsTestSeam::GetRigInstance(const FAnimNode_RL5& Node)
{
	return Node.Binding.IsValid() ? Node.Binding->Instance.Get() : nullptr;
}

bool FRL5SharedRigsTestSeam::HasBinding(const FAnimNode_RL5& Node)
{
	return Node.Binding.IsValid();
}

bool FRL5SharedRigsTestSeam::SetStreamingState(FAnimNode_RL5& Node, TOptional<FRL5MeshStreamingState> State) const
{
	if (!Node.Binding.IsValid())
	{
		return false;
	}
	Node.Binding->TestStreamingState = State;
	return true;
}

FAnimNode_RL5::FBinding::FEvaluationRecord FRL5SharedRigsTestSeam::GetEvaluationRecord(const FAnimNode_RL5& Node)
{
	return Node.Binding.IsValid() ? Node.Binding->TestRecord : FAnimNode_RL5::FBinding::FEvaluationRecord();
}

bool FRL5SharedRigsTestSeam::RewriteTheBoundJoints(FAnimNode_RL5& Node, TFunctionRef<void(TArray<FRL5JointMapping>& Joints)> Rewrite)
{
	if (!Node.Binding.IsValid() || !Node.Binding->Holder.Mapping.IsValid() || !Node.Binding->Holder.Mapping->LODs.IsValidIndex(static_cast<int32>(Node.Binding->RigLOD.Value)))
	{
		return false;
	}
	FAnimNode_RL5::FBinding& Bound = *Node.Binding;
	const TSharedRef<FRL5MeshMapping> Rewritten = MakeShareable(new FRL5MeshMapping(*Bound.Holder.Mapping));
	Rewrite(Rewritten->LODs[static_cast<int32>(Bound.RigLOD.Value)].Joints);
	Bound.Holder.Mapping = Rewritten;
	Bound.bPoseStale = true;
	return true;
}

const FRL5MeshMappingSummary& FRL5SharedRigsTestSeam::GetSummary(const FRL5MeshMapping& Mapping)
{
	return Mapping.Summary;
}

const FRL5MeshMapping::FIndexedCurve& FRL5SharedRigsTestSeam::GetControlCurves(const FRL5MeshMapping& Mapping)
{
	return Mapping.ControlCurves;
}

const FRL5MeshMapping::FIndexedCurve& FRL5SharedRigsTestSeam::GetMaskCurves(const FRL5MeshMapping& Mapping)
{
	return Mapping.MaskCurves;
}

void FRL5SharedRigsTestSeam::LetGo(const FRL5SharedRig& Rig, TSharedPtr<const FRL5MeshCapture>&& Mesh, TSharedPtr<const FRL5MeshMapping>&& Mapping)
{
	FRL5Residency::ReleaseOnAWorker(Rig, MoveTemp(Mesh), MoveTemp(Mapping));
}

uint32 FRL5SharedRigsTestSeam::GetBindGeneration(const FRL5Residency& Residency)
{
	return Residency.GetBindGeneration();
}

bool FRL5SharedRigsTestSeam::EndFrame(FRL5Residency& Residency, double NowSeconds, const FRL5FrameEnd* FrameEnd)
{
	const bool bMoved = Residency.Advance(NowSeconds, FrameEnd);
	Residency.OnEndFrame(NowSeconds);
	return bMoved;
}

void FRL5SharedRigsTestSeam::OnEndFrame(FRL5Residency& Residency, double NowSeconds)
{
	Residency.OnEndFrame(NowSeconds);
}

int32 FRL5SharedRigsTestSeam::GetFinestLODAlive(const FRL5Residency& Residency)
{
	const TOptional<FRL5MeshLOD> Finest = Residency.GetFinestMeshLODInUse();
	return Finest.IsSet() ? Finest->Value : INDEX_NONE;
}

int32 FRL5SharedRigsTestSeam::GetNumComponents(const FRL5Residency& Residency)
{
	return Residency.KeptAlive.Components.Num();
}

TArray<TWeakPtr<const FRL5MeshCapture>> FRL5SharedRigsTestSeam::GetClaimedCaptures(const FRL5Residency& Residency)
{
	TArray<TWeakPtr<const FRL5MeshCapture>> Captures;
	for (const FRL5Residency::FClaimedMesh& Each : Residency.ClaimedMeshes)
	{
		Captures.Emplace(Each.Capture);
	}
	return Captures;
}

bool FRL5SharedRigsTestSeam::IsRigTaken(const FRL5Residency& Residency)
{
	return Residency.bRigTaken;
}

EDNA3ResidencyPolicy FRL5SharedRigsTestSeam::GetPolicy(const FRL5Residency& Residency)
{
	return Residency.Policy;
}

EDNA3EvictionPolicy FRL5SharedRigsTestSeam::GetEviction(const FRL5Residency& Residency)
{
	return Residency.Eviction;
}

rl5::UnitRepresentation FRL5SharedRigsTestSeam::GetRepresentation(const FRL5Residency& Residency)
{
	return Residency.Representation;
}

void FRL5SharedRigsTestSeam::ReleaseCompletedTask(FRL5Residency& Residency, const FRL5FrameEnd* FrameEnd)
{
	Residency.ReleaseCompletedTask(FrameEnd);
}

int32 FRL5SharedRigsTestSeam::GetNumLiveHolders(const FRL5SharedRig& Rig)
{
	return Rig.Holders.Num();
}

TOptional<FRL5FrameEnd> FRL5SharedRigsTestSeam::MakeFrameEnd(const URL5SharedRigs& Rigs)
{
	return Rigs.MakeFrameEnd();
}

void FRL5SharedRigsTestSeam::AdvanceFrameEnd(URL5SharedRigs& Rigs, double NowSeconds)
{
	Rigs.AdvanceFrameEnd(NowSeconds);
}

void FRL5SharedRigsTestSeam::OnEndFrame(URL5SharedRigs& Rigs)
{
	Rigs.OnEndFrame();
}

void FRL5SharedRigsTestSeam::OnWorldTickStart(URL5SharedRigs& Rigs)
{
	Rigs.OnWorldTickStart(nullptr, LEVELTICK_All, 0.0f);
}

void FRL5SharedRigsTestSeam::OnWorldTickEnd(URL5SharedRigs& Rigs)
{
	Rigs.OnWorldTickEnd(nullptr, LEVELTICK_All, 0.0f);
}

FRL5RigLogic* FRL5SharedRigsTestSeam::GetRigLogic(FRL5Residency& Residency, const FRL5FrameEnd& FrameEnd)
{
	return Residency.GetRigLogic(FrameEnd);
}

bool FRL5SharedRigsTestSeam::LaunchMapPass(FRL5Residency& Residency, uint32 FirstLOD)
{
	if (!Residency.Rig.IsValid())
	{
		return false;
	}
	return Residency.LaunchMapPass(Residency.Image->TryLockToFetch(), FRL5RigLOD{FirstLOD}, Residency.ListLiveHolders(ERL5HolderFilter::Live), false);
}

const FRL5RigNames* FRL5SharedRigsTestSeam::GetNames(const FRL5SharedRig& Rig)
{
	return Rig.GetNames();
}

FRL5RigLogic& FRL5SharedRigsTestSeam::GetRigLogicOf(FRL5Residency& Residency, const FRL5FrameEnd& FrameEnd)
{
	return Residency.Rig->GetRigLogic(FrameEnd);
}

uint32 FRL5SharedRigsTestSeam::GetNumResidencyLookups(const URL5SharedRigs& Rigs)
{
	return Rigs.TestRecord.NumResidencyLookups;
}

uint32 FRL5SharedRigsTestSeam::GetNumTaskWaitsOnTheGameThread(const FRL5Residency& Residency)
{
	return Residency.Task.TestRecord.NumTaskWaitsOnTheGameThread;
}

void FRL5SharedRigsTestSeam::IssueOnAWorker(FRL5Residency& Residency)
{
	Residency.Task.Issue = FRL5ResidencyTask::EIssue::OnAWorker;
}

void FRL5SharedRigsTestSeam::HoldTheNextLaunch(FRL5Residency& Residency, const UE::Tasks::FTaskEvent& Held)
{
	Residency.Task.TestRecord.LaunchHeld.Emplace(Held);
}

void FRL5SharedRigsTestSeam::WaitForTheIssue(const FRL5Residency& Residency)
{
	const double Deadline = FPlatformTime::Seconds() + 30.0;
	while (Residency.Task.TestRecord.LastIssue.IsValid() && !Residency.Task.TestRecord.LastIssue.IsCompleted() && FPlatformTime::Seconds() < Deadline)
	{
		FPlatformProcess::Sleep(0.001f);
	}
}

const FDNA3LockedImage& FRL5SharedRigsTestSeam::GetLockedOfTheEndedTask(FRL5Residency& Residency)
{
	check(Residency.IsTaskComplete());
	return Residency.Task.GetResult().Locked;
}

const FRL5ResidencyUpdate* FRL5SharedRigsTestSeam::GetArrivalOfTheEndedTask(FRL5Residency& Residency)
{
	check(Residency.IsTaskComplete());
	return Residency.Task.GetResult().Arrival.GetPtrOrNull();
}

#if WITH_EDITOR
void FRL5SharedRigsTestSeam::LetGoOfCompilingManager(URL5SharedRigs& Rigs)
{
	Rigs.LetGoOfCompilingManager();
}

void FRL5SharedRigsTestSeam::TakeCompilingManager(URL5SharedRigs& Rigs)
{
	Rigs.TakeCompilingManager();
}
#endif

#endif
