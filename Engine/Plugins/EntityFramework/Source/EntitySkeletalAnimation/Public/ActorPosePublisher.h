// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Delegates/IDelegateInstance.h"
#include "Module/SystemReference.h"
#include "Module/UAFWeakSystemReference.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/NonNullPointer.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#define UE_API ENTITYSKELETALANIMATION_API

class UObject;
class USkeletalMeshComponent;
struct FActorPosePublisherOutputAdapter;
struct FMeshEntityComponentImpl_Skinned;

namespace UE::UAF
{
struct FUAFModifierAnimNodeDesc;
}

namespace verse
{
class mesh_component;
}

namespace UE::EntitySkeletalAnimation
{

/**
 * Publishes an externally evaluated pose to a scene-graph mesh (UE-391671). The source is an actor-side
 * USkeletalMeshComponent (the pose its Animation Blueprint evaluates), another UAF system's output pose,
 * another scene-graph mesh's modifier-stack output, or nothing. With nothing, the pose is the reference pose, for an
 * owner that takes over the system's output. A standalone single-node UAF system republishes the source
 * pose (tick-ordered after the source produces it where the source's lifetime allows) and installs itself as the
 * target mesh_component's external render output, read in place of the modifier-stack render output. The
 * game-side owner that knows both endpoints decides when to create/destroy it and holds all policy around it,
 * including any source state management.
 *
 * Experimental: do not call this class or copy this pattern into new code. It is a temporary, single-consumer
 * seam that may change or be removed without notice (UE-391671). New consumers would make that removal harder.
 * Drive scene-graph meshes through modifier stacks instead.
 */
class FActorPosePublisher
{
public:
	// Shapes the graph a publisher builds on its target. The defaults publish the source pose unchanged.
	struct FGraphOptions
	{
		// Out-of-line so callers constructing default FGraphOptions do not need FUAFModifierAnimNodeDesc's definition.
		UE_API FGraphOptions();
		UE_API ~FGraphOptions();
		UE_API FGraphOptions(const FGraphOptions&);
		UE_API FGraphOptions(FGraphOptions&&);
		UE_API FGraphOptions& operator=(const FGraphOptions&);
		UE_API FGraphOptions& operator=(FGraphOptions&&);

		// Modifiers wrapped around the published pose, in FUAFAnimNodeDescEx order (index 0 wraps the pose first).
		// Each must consume and produce one pose, e.g. RigLogic.
		TArray<TInstancedStruct<UE::UAF::FUAFModifierAnimNodeDesc>> Modifiers;
	};

	// Shapes how the actor-source overload reads its source. The defaults publish the source mesh's bones only.
	struct FActorSourceOptions
	{
		// Initialized here, not by a default member initializer: TryCreate's "= {}" default argument is parsed inside
		// FActorPosePublisher, where clang cannot use a nested class's default member initializers yet.
		FActorSourceOptions()
			: CurveSourceMesh(nullptr)
		{
		}

		// Opts into curves: the published pose also carries this component's curves, e.g. a head part whose Animation
		// Blueprint converts the source's facial curves into RigLogic controls. Pass the source mesh for its own curves.
		// The curves are copied on the game thread each time it finalizes a pose, the read waits for its tick, and
		// IsValid() turns false once it dies.
		USkeletalMeshComponent* CurveSourceMesh;
	};

	// Returns null while creation is not possible yet (the target's skinned implementation appears only once its
	// mesh asset resolves) or if system creation fails. Owners retry every frame until creation succeeds. Bones
	// only until the UAF value runtime carries curves/attributes (InSourceOptions can opt into curves), and the
	// source pose is read a frame late on any tick group that evaluates after PrePhysics. The target renders at the
	// source component's world transform, since the pose is relative to it; the target entity's own transform is left
	// untouched. InGraphOptions applies to every overload.
	UE_EXPERIMENTAL(5.8, "FActorPosePublisher is a temporary single-consumer seam. It may change or be removed without deprecation.")
	[[nodiscard]] static UE_API TUniquePtr<FActorPosePublisher> TryCreate(TNonNullPtr<USkeletalMeshComponent> InSourceMesh, TNonNullPtr<verse::mesh_component> InTargetMesh, const FGraphOptions& InGraphOptions = {}, const FActorSourceOptions& InSourceOptions = {});

	// Same as above with another UAF system as the source. InSourceOutputEventName is the source event after which
	// its output pose is final for the frame (typically its last user event), and orders the read after it so the
	// published pose is the same frame's. That prerequisite edge can only be unhooked while the source is alive,
	// so owners must destroy the publisher no later than the source system, or the edge dangles once the source is
	// freed. Pass NAME_None to add no edge: the pose is then read a frame late, but the source may die freely.
	// Returns null if the source is not alive.
	UE_EXPERIMENTAL(5.8, "FActorPosePublisher is a temporary single-consumer seam. It may change or be removed without deprecation.")
	[[nodiscard]] static UE_API TUniquePtr<FActorPosePublisher> TryCreate(const FUAFWeakSystemReference& InSourceSystem, FName InSourceOutputEventName, TNonNullPtr<verse::mesh_component> InTargetMesh, const FGraphOptions& InGraphOptions = {});

	// Same as above with another scene-graph mesh as the source: republishes whatever that mesh currently renders
	// from, a publisher installed on it first (e.g. a body driven from an actor pose, so parts chain off it), else
	// its modifier stack's top entry. Returns null until both meshes are skinned and the source renders from a
	// system. IsValid() turns false when the source switches systems, so owners recreate and follow it.
	// Ordering follows the source's lifetime: a publisher-backed source is read the same frame, and its owner must
	// tear this publisher down before that one (parts before body); a stack top entry is replaced whenever the
	// stack changes and could be freed with an edge still on it, so it gets no edge and is read a frame late.
	UE_EXPERIMENTAL(5.8, "FActorPosePublisher is a temporary single-consumer seam. It may change or be removed without deprecation.")
	[[nodiscard]] static UE_API TUniquePtr<FActorPosePublisher> TryCreate(TNonNullPtr<verse::mesh_component> InSourceMesh, TNonNullPtr<verse::mesh_component> InTargetMesh, const FGraphOptions& InGraphOptions = {});

	// Same as above with no source. The system outputs the target's reference pose. Use it when an owner replaces the
	// output of the system a mesh renders from (UE::UAF::AddSystemOutputFilter) and the mesh renders from none.
	// Returns null until the target is skinned.
	UE_EXPERIMENTAL(5.8, "FActorPosePublisher is a temporary single-consumer seam. It may change or be removed without deprecation.")
	[[nodiscard]] static UE_API TUniquePtr<FActorPosePublisher> TryCreate(TNonNullPtr<verse::mesh_component> InTargetMesh);

	// Returns the system InMesh renders from. That is the installed publisher's system, or else the system of the top
	// entry of its modifier stack. Invalid while InMesh is not skinned or renders from neither.
	UE_EXPERIMENTAL(5.8, "FActorPosePublisher is a temporary single-consumer seam. It may change or be removed without deprecation.")
	[[nodiscard]] static UE_API FUAFWeakSystemReference GetRenderOutputSystem(TNonNullPtr<verse::mesh_component> InMesh);

	// True when InMesh is skinned and currently renders from a system (an installed publisher or a stack entry),
	// i.e. it can be a source for the mesh-to-mesh TryCreate right now.
	UE_EXPERIMENTAL(5.8, "FActorPosePublisher is a temporary single-consumer seam. It may change or be removed without deprecation.")
	static UE_API bool HasRenderOutput(TNonNullPtr<verse::mesh_component> InMesh);

	// Uninstalls from the target unless a newer publisher already rebound it, unhooks the source dependency (tick
	// or system event) while the source is still alive, and releases the system.
	UE_API ~FActorPosePublisher();

	FActorPosePublisher(const FActorPosePublisher&) = delete;
	FActorPosePublisher& operator=(const FActorPosePublisher&) = delete;

	// True while the published system, the target's skinned implementation and the source (if it has one) are alive.
	// A sourceless publisher is also valid only while the target still renders from its system. Owners drop and
	// recreate the publisher when this turns false.
	UE_API bool IsValid() const;

#if WITH_EDITOR
	// Runs the system's initial tick so editor worlds that don't tick still produce a pose. Call after all
	// source-mesh state the pose scrape observes (e.g. forced LOD) is in place.
	UE_API void RunInitialTickInEditor() const;
#endif

private:
	friend struct ::FMeshEntityComponentImpl_Skinned;

	FActorPosePublisher() = default;

	// Builds the system hosted on InHostObject and installs it as InTargetMesh's external render
	// output. The returned publisher still has to have its InputPose aimed at a source and be tick-ordered after it.
	static TUniquePtr<FActorPosePublisher> CreateForTarget(TNonNullPtr<UObject> InHostObject, TNonNullPtr<verse::mesh_component> InTargetMesh, const FGraphOptions& InGraphOptions = {});

	// At most one of SourceMesh and SourceSystem is set, selecting which dependency the destructor unhooks. Neither is
	// set for a sourceless publisher (bHasSource false).
	TWeakObjectPtr<USkeletalMeshComponent> SourceMesh;
	FUAFWeakSystemReference SourceSystem;
	FName SourceOutputEventName;

	// Optional, alongside SourceMesh: FActorSourceOptions::CurveSourceMesh, and the hook that copies its curves.
	TWeakObjectPtr<USkeletalMeshComponent> CurveSourceMesh;
	FDelegateHandle CurveSourceFinalizedHandle;

	// Set alongside SourceSystem by the mesh-to-mesh path. IsValid() then also requires SourceSystem to still be
	// what this mesh renders from.
	TWeakObjectPtr<verse::mesh_component> SourceSceneGraphMesh;

	TWeakObjectPtr<verse::mesh_component> TargetMesh;

	// The target's skinned implementation, which the system outputs to through OutputAdapter. The implementation lists
	// this publisher in BoundPosePublishers and clears OutputAdapter's target when either of them is destroyed.
	FMeshEntityComponentImpl_Skinned* BoundTargetImpl = nullptr;

	// The system's output adapter, a component of the system that forwards to BoundTargetImpl. Valid while System is.
	FActorPosePublisherOutputAdapter* OutputAdapter = nullptr;

	// False for a publisher made by the sourceless TryCreate. Its validity depends only on the system and the target.
	bool bHasSource = true;

	// Keeps the target's render transform on the actor source's component transform. Set only by the actor path.
	FDelegateHandle SourceTransformUpdatedHandle;

	// The publisher system and the root input variable context its host must own one level above it.
	UE::UAF::FSystemReference System;
	TSharedPtr<UE::UAF::FUAFInputVariableContext> InputVariableContext;
};

}

#undef UE_API
