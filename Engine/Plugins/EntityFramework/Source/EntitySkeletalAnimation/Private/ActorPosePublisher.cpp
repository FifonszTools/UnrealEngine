// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ActorPosePublisher.h"

#include "ActorPosePublisherOutputAdapter.h"
#include "AnimNode/UAFRunAnimNodeComponent.h"
#include "Animation/AnimCurveUtils.h"
#include "Animation/AnimInstance.h"
#include "Components/SkeletalMeshComponent.h"
#include "Graph/AnimNext_LODPose.h"
#include "HAL/CriticalSection.h"
#include "ISystemOutputAdapter.h"
#include "MeshEntityComponent.h"
#include "MeshEntityComponentImpl_Skinned.h"
#include "Misc/ScopeLock.h"
#include "ModifierStack/EntitySkeletonModifierStackImpl.h"
#include "Module/AnimNextModuleInitMethod.h"
#include "Module/AnimNextModuleInstance.h"
#include "Module/ModuleTaskContext.h"
#include "Module/RigUnit_AnimNextModuleEvents.h"
#include "Module/SystemDependency.h"
#include "Module/SystemReference.h"
#include "Module/UAFWeakSystemReference.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/SharedPointer.h"
#include "UAF/AnimNodeCore/UAFAnimNodeDescEx.h"
#include "UAF/AnimNodeCore/UAFModifierAnimNodeDesc.h"
#include "UAF/AnimNodes/UAFUseExternalPoseNode.h"
#include "UAF/UAFAssetData.h"
#include "UAF/ValueRuntime/IVirtualValueBundle.h"
#include "UAF/ValueRuntime/ValueBundle.h"
#include "UAF/ValueRuntime/ValueBundleComponentOutput.h"
#include "Variables/UAFInputVariableContext.h"

namespace
{

FMeshEntityComponentImpl_Skinned* GetSkinnedImpl(verse::mesh_component* InMesh)
{
	return InMesh != nullptr ? InMesh->GetImplementationAs<FMeshEntityComponentImpl_Skinned>() : nullptr;
}

// The system a mesh currently renders from, with the same precedence as FMeshEntityComponentImpl_Skinned::UpdateSkinning:
// an installed external render output over the stack's top entry. Invalid while the mesh is not skinned or has neither.
struct FMeshRenderOutput
{
	FUAFWeakSystemReference System;

	// True when System belongs to another publisher, whose owner controls its lifetime, rather than to a stack entry
	// that is replaced whenever the stack changes.
	bool bIsExternal = false;
};

FMeshRenderOutput GetRenderOutput(verse::mesh_component* InMesh)
{
	FMeshRenderOutput Result;
	const FMeshEntityComponentImpl_Skinned* SkinnedImpl = GetSkinnedImpl(InMesh);
	if (SkinnedImpl == nullptr)
	{
		return Result;
	}

	if (SkinnedImpl->ExternalRenderOutputSystemRef.IsValid())
	{
		Result.System = SkinnedImpl->ExternalRenderOutputSystemRef;
		Result.bIsExternal = true;
	}
	else if (SkinnedImpl->ModifierStackImpl != nullptr)
	{
		Result.System = SkinnedImpl->ModifierStackImpl->GetRenderOutputSystemRef();
	}
	return Result;
}

// The curve source's curves, copied on the game thread for the publisher's graph, which runs on a worker thread. The
// graph cannot read the anim instance's curve list itself: its tick prerequisite only orders it after the curve
// source's evaluation, and the game thread can still reset or refill the list during the read (an anim instance swap,
// an unregister, a forced re-evaluation).
class FCurveSnapshot
{
public:
	// Game thread only.
	void CaptureFrom(const USkeletalMeshComponent& InCurveSourceMesh)
	{
		// The anim instance's curve list, not the component's curve buffer, which exists in editor builds only. The list
		// holds the final curves, post-process graph included: both instances evaluate into one curve, which the engine
		// hands to the main instance, or to the post-process instance when there is no main one.
		// It also holds update-rate interpolated curves, unless a.ParallelAnimInterpolation is 0: the engine then
		// interpolates the component's curve buffer only, and applies its own morph target and material curves from
		// this same un-interpolated list, so the published curves still match what the curve source shows.
		const UAnimInstance* CurveInstance = InCurveSourceMesh.GetAnimInstance() != nullptr ? InCurveSourceMesh.GetAnimInstance() : InCurveSourceMesh.GetPostProcessInstance();

		FScopeLock Lock(&Mutex);
		Curves.Reset();
		if (CurveInstance != nullptr)
		{
			const TMap<FName, float>& CurveList = CurveInstance->GetAnimationCurveList(EAnimCurveType::AttributeCurve);
			Curves.Reserve(CurveList.Num());
			for (const TPair<FName, float>& Curve : CurveList)
			{
				Curves.Emplace(Curve.Key, Curve.Value);
			}
		}
	}

	void CopyTo(FBlendedHeapCurve& OutCurves) const
	{
		FScopeLock Lock(&Mutex);
		UE::Anim::FCurveUtils::BuildUnsorted(OutCurves, TConstArrayView<TTuple<FName, float>>(Curves));
	}

private:
	mutable FCriticalSection Mutex;
	TArray<TTuple<FName, float>> Curves;
};

// The pose published for FActorSourceOptions::CurveSourceMesh: the source mesh's bones through UAF's own component
// output, which carries no curves, plus the curve source's curves. Holds the last captured curves once the curve
// source is gone, until the owner sees IsValid() turn false.
class FVirtualValueBundle_ComponentOutputWithCurves final : public UE::UAF::IVirtualValueBundle
{
public:
	FVirtualValueBundle_ComponentOutputWithCurves(USkeletalMeshComponent& InSourceMesh, const TSharedRef<const FCurveSnapshot>& InCurveSnapshot)
		: CurveSnapshot(InCurveSnapshot)
	{
		UE::UAF::SetValueBundleAsComponentOutput(SourceBundle, &InSourceMesh);
	}

private:
	// IVirtualValueBundle interface
	virtual const FAnimNextGraphLODPose* GetLODPose() const override
	{
		const FAnimNextGraphLODPose* SourcePose = SourceBundle.GetImplChecked().GetLODPose();
		if (SourcePose == nullptr)
		{
			return nullptr;
		}

		CachedPose.LODPose = SourcePose->LODPose;
		CachedPose.Attributes.CopyFrom(SourcePose->Attributes);

		// Curves are name-keyed, so they need no LOD or skeleton mapping onto the source mesh's pose.
		CurveSnapshot->CopyTo(CachedPose.Curves);
		return &CachedPose;
	}

	FUAFValueBundle SourceBundle;
	TSharedRef<const FCurveSnapshot> CurveSnapshot;
	mutable FAnimNextGraphLODPose CachedPose;
};

}

namespace UE::EntitySkeletalAnimation
{

FActorPosePublisher::FGraphOptions::FGraphOptions() = default;
FActorPosePublisher::FGraphOptions::~FGraphOptions() = default;
FActorPosePublisher::FGraphOptions::FGraphOptions(const FGraphOptions&) = default;
FActorPosePublisher::FGraphOptions::FGraphOptions(FGraphOptions&&) = default;
FActorPosePublisher::FGraphOptions& FActorPosePublisher::FGraphOptions::operator=(const FGraphOptions&) = default;
FActorPosePublisher::FGraphOptions& FActorPosePublisher::FGraphOptions::operator=(FGraphOptions&&) = default;

TUniquePtr<FActorPosePublisher> FActorPosePublisher::CreateForTarget(TNonNullPtr<UObject> InHostObject, TNonNullPtr<verse::mesh_component> InTargetMesh, const FGraphOptions& InGraphOptions)
{
	using namespace UE::UAF;

	// The skinned impl appears only once the target's mesh asset resolves. The owner retries until it does.
	FMeshEntityComponentImpl_Skinned* TargetImpl = GetSkinnedImpl(InTargetMesh.Get());
	if (TargetImpl == nullptr)
	{
		return nullptr;
	}

	// Republishes whatever InputPose points at, which the caller aims at its source, through any requested modifiers.
	TInstancedStruct<FUAFAnimNodeDesc> InputPoseNode = TInstancedStruct<FUAFAnimNodeDesc>::Make<FUAFUseExternalPoseNodeDesc>();
	InputPoseNode.GetMutable<FUAFUseExternalPoseNodeDesc>().InputPose = FUAFRunAnimNodeData::GetInputPoseVariableReference();

	TInstancedStruct<FUAFSystemFactoryAsset> SystemFactoryAsset = TInstancedStruct<FUAFSystemFactoryAsset>::Make<FUAFSystemFactoryAsset_AnimNode>(FUAFAnimNodeDescEx::Make(InputPoseNode, InGraphOptions.Modifiers), NAME_None);

	// FSystemReference requires its host to own the root input variable context one level above the system.
	// No FUAFEntityMeshReferenceModuleComponent is injected: its only consumer is entity movement trajectory
	// support, which a passthrough graph has no use for.
	TSharedRef<FUAFInputVariableContext> InputVariableContext = FUAFInputVariableContext::Create();
	FSystemReference System(SystemFactoryAsset, InHostObject.Get(), EAnimNextModuleInitMethod::InitializeAndPauseInEditor, InputVariableContext);
	if (!System.IsValid())
	{
		return nullptr;
	}

	// Constructed only past the fallible steps, so the destructor never has a half-built publisher to unwind.
	TUniquePtr<FActorPosePublisher> Publisher = TUniquePtr<FActorPosePublisher>(new FActorPosePublisher());
	Publisher->TargetMesh = InTargetMesh.Get();
	Publisher->InputVariableContext = InputVariableContext;
	Publisher->System = MoveTemp(System);

	FActorPosePublisherOutputAdapter& OutputAdapter = Publisher->System.Ptr->GetOrAddComponent<FActorPosePublisherOutputAdapter>();
	OutputAdapter.SetTarget(*TargetImpl);
	Publisher->System.BindOutputToAdapter(OutputAdapter);
	Publisher->OutputAdapter = &OutputAdapter;
	Publisher->BoundTargetImpl = TargetImpl;

	// An actor-backed publisher that the target renders from set the target's render transform override, and stops
	// updating it once this publisher takes the target, so the override goes with it.
	for (const FActorPosePublisher* Previous : TargetImpl->BoundPosePublishers)
	{
		if (Previous->SourceTransformUpdatedHandle.IsValid() && TargetImpl->ExternalRenderOutputSystemRef == FUAFWeakSystemReference(Previous->System))
		{
			InTargetMesh->ClearRenderTransformOverride();
			break;
		}
	}
	TargetImpl->BoundPosePublishers.Add(Publisher.Get());
	TargetImpl->ExternalRenderOutputSystemRef = FUAFWeakSystemReference(Publisher->System);

	return Publisher;
}

TUniquePtr<FActorPosePublisher> FActorPosePublisher::TryCreate(TNonNullPtr<USkeletalMeshComponent> InSourceMesh, TNonNullPtr<verse::mesh_component> InTargetMesh, const FGraphOptions& InGraphOptions, const FActorSourceOptions& InSourceOptions)
{
	using namespace UE::UAF;

	TUniquePtr<FActorPosePublisher> Publisher = CreateForTarget(InSourceMesh, InTargetMesh, InGraphOptions);
	if (!Publisher.IsValid())
	{
		return nullptr;
	}
	Publisher->SourceMesh = InSourceMesh.Get();

	// One-time wiring, not a per-frame push: the bundle holds the source mesh weakly and rescrapes it on every read.
	FUAFValueBundle SourceBundle;
	if (InSourceOptions.CurveSourceMesh != nullptr)
	{
		Publisher->CurveSourceMesh = InSourceOptions.CurveSourceMesh;

		// Refreshed whenever the curve source finalizes a pose. Its tick does that before completing, so the tick edge
		// below keeps the curves the same frame's, unless it blends physics: that defers the pose, and with it these
		// curves, to the end of physics.
		const TSharedRef<FCurveSnapshot> CurveSnapshot = MakeShared<FCurveSnapshot>();
		Publisher->CurveSourceFinalizedHandle = InSourceOptions.CurveSourceMesh->RegisterOnBoneTransformsFinalizedDelegate(FOnBoneTransformsFinalizedMultiCast::FDelegate::CreateLambda(
			[CurveSnapshot, WeakCurveSourceMesh = Publisher->CurveSourceMesh]()
			{
				if (const USkeletalMeshComponent* CurveSource = WeakCurveSourceMesh.Get())
				{
					CurveSnapshot->CaptureFrom(*CurveSource);
				}
			}));

		// Seeded with the current curves so a curve source that skips evaluating this frame still publishes them. An
		// evaluation in flight is writing the curve list on a worker thread, and seeds through the hook above instead.
		if (!InSourceOptions.CurveSourceMesh->IsRunningParallelEvaluation())
		{
			CurveSnapshot->CaptureFrom(*InSourceOptions.CurveSourceMesh);
		}

		SourceBundle.SetAs<FVirtualValueBundle_ComponentOutputWithCurves>(*InSourceMesh, CurveSnapshot);
	}
	else
	{
		SetValueBundleAsComponentOutput(SourceBundle, InSourceMesh.Get());
	}

	const FAnimNextVariableReference InputPoseRef = FUAFRunAnimNodeData::GetInputPoseVariableReference();
	Publisher->System.QueueTask([InputPoseRef, WeakSourceMesh = Publisher->SourceMesh, SourceBundle](const FModuleTaskContext& InContext)
	{
		// The task runs after creation, so the source can die in between. A source that did leaves the bundle
		// empty, which reads as no pose just like the old null-component bundle.
		const FUAFValueBundle InputBundle = WeakSourceMesh.IsValid() ? SourceBundle : FUAFValueBundle();

		InContext.AccessVariable<FUAFValueBundle>(InputPoseRef, [&InputBundle](FUAFValueBundle& InVariableBundle)
		{
			InVariableBundle = InputBundle;
		});
	});

	// A raw tick edge is a completed-pose guarantee: the source tick's completion handle fences its parallel anim
	// evaluation.
	Publisher->System.AddDependency(InSourceMesh.Get(), InSourceMesh->PrimaryComponentTick, FRigUnit_AnimNextPrePhysicsEvent::DefaultEventName, ESystemDependency::Prerequisite);
	if (InSourceOptions.CurveSourceMesh != nullptr && InSourceOptions.CurveSourceMesh != InSourceMesh.Get())
	{
		Publisher->System.AddDependency(InSourceOptions.CurveSourceMesh, InSourceOptions.CurveSourceMesh->PrimaryComponentTick, FRigUnit_AnimNextPrePhysicsEvent::DefaultEventName, ESystemDependency::Prerequisite);
	}

	// The pose is relative to the source component, so the target renders where that component is. The target entity
	// follows the actor's root instead, which misses the mesh's relative transform and any per-frame smoothing of it,
	// and a replicated target entity can trail the locally predicted actor.
	auto SnapTargetToSource = [WeakTargetMesh = Publisher->TargetMesh, WeakSystem = FUAFWeakSystemReference(Publisher->System)](USceneComponent* InSource, EUpdateTransformFlags, ETeleportType)
	{
		verse::mesh_component* Target = WeakTargetMesh.Get();
		const FMeshEntityComponentImpl_Skinned* TargetImpl = GetSkinnedImpl(Target);
		if (TargetImpl != nullptr && InSource != nullptr && TargetImpl->ExternalRenderOutputSystemRef == WeakSystem)
		{
			Target->SetRenderTransformOverride(InSource->GetComponentTransform());
		}
	};
	SnapTargetToSource(InSourceMesh.Get(), EUpdateTransformFlags::None, ETeleportType::None);
	Publisher->SourceTransformUpdatedHandle = InSourceMesh->TransformUpdated.AddLambda(MoveTemp(SnapTargetToSource));

	return Publisher;
}

TUniquePtr<FActorPosePublisher> FActorPosePublisher::TryCreate(const FUAFWeakSystemReference& InSourceSystem, FName InSourceOutputEventName, TNonNullPtr<verse::mesh_component> InTargetMesh, const FGraphOptions& InGraphOptions)
{
	using namespace UE::UAF;

	if (!InSourceSystem.IsValid())
	{
		return nullptr;
	}

	// The target is the only UObject in play, so it hosts the system (the world it ticks in, and the object the
	// tick edge onto the source is validated against).
	TUniquePtr<FActorPosePublisher> Publisher = CreateForTarget(InTargetMesh, InTargetMesh, InGraphOptions);
	if (!Publisher.IsValid())
	{
		return nullptr;
	}
	Publisher->SourceSystem = InSourceSystem;
	Publisher->SourceOutputEventName = InSourceOutputEventName;

	// One-time wiring: the bundle holds the source weakly and reads its output component on every read. Once the
	// source dies the bundle keeps its last read, so IsValid() is the owner's signal to drop this publisher.
	const FAnimNextVariableReference InputPoseRef = FUAFRunAnimNodeData::GetInputPoseVariableReference();
	Publisher->System.QueueTask([InputPoseRef, SourceSystem = InSourceSystem](const FModuleTaskContext& InContext)
	{
		FUAFValueBundle InputBundle;
		InputBundle.SetAsSystemOutput(SourceSystem);

		InContext.AccessVariable<FUAFValueBundle>(InputPoseRef, [&InputBundle](FUAFValueBundle& InVariableBundle)
		{
			InVariableBundle = InputBundle;
		});
	});

	if (!InSourceOutputEventName.IsNone())
	{
		Publisher->System.AddSystemEventDependency(FRigUnit_AnimNextPrePhysicsEvent::DefaultEventName, InSourceSystem, InSourceOutputEventName, ESystemDependency::Prerequisite);
	}

	return Publisher;
}

TUniquePtr<FActorPosePublisher> FActorPosePublisher::TryCreate(TNonNullPtr<verse::mesh_component> InSourceMesh, TNonNullPtr<verse::mesh_component> InTargetMesh, const FGraphOptions& InGraphOptions)
{
	if (InSourceMesh == InTargetMesh)
	{
		return nullptr;
	}

	const FMeshRenderOutput Source = GetRenderOutput(InSourceMesh.Get());
	if (!Source.System.IsValid())
	{
		return nullptr;
	}

	// A publisher-backed source finishes its pose in PrePhysics.
	// A stack top entry gets no edge: it is replaced with the stack and could be freed with the edge still on it.
	const FName SourceOutputEventName = Source.bIsExternal ? FName(FRigUnit_AnimNextPrePhysicsEvent::DefaultEventName) : FName(NAME_None);

	TUniquePtr<FActorPosePublisher> Publisher = TryCreate(Source.System, SourceOutputEventName, InTargetMesh, InGraphOptions);
	if (Publisher.IsValid())
	{
		Publisher->SourceSceneGraphMesh = InSourceMesh.Get();
	}
	return Publisher;
}

TUniquePtr<FActorPosePublisher> FActorPosePublisher::TryCreate(TNonNullPtr<verse::mesh_component> InTargetMesh)
{
	// The passthrough with InputPose left unset outputs the reference pose.
	TUniquePtr<FActorPosePublisher> Publisher = CreateForTarget(InTargetMesh, InTargetMesh);
	if (Publisher.IsValid())
	{
		Publisher->bHasSource = false;
	}
	return Publisher;
}

FUAFWeakSystemReference FActorPosePublisher::GetRenderOutputSystem(TNonNullPtr<verse::mesh_component> InMesh)
{
	return GetRenderOutput(InMesh.Get()).System;
}

bool FActorPosePublisher::HasRenderOutput(TNonNullPtr<verse::mesh_component> InMesh)
{
	return GetRenderOutput(InMesh.Get()).System.IsValid();
}

FActorPosePublisher::~FActorPosePublisher()
{
	using namespace UE::UAF;

	// Only clear the target's read binding if it is still ours: the target may already have been rebound by a
	// newer publisher before this one is destroyed.
	if (FMeshEntityComponentImpl_Skinned* TargetImpl = GetSkinnedImpl(TargetMesh.Get()); TargetImpl != nullptr && TargetImpl->ExternalRenderOutputSystemRef == FUAFWeakSystemReference(System))
	{
		TargetImpl->ExternalRenderOutputSystemRef = FUAFWeakSystemReference();
		if (SourceTransformUpdatedHandle.IsValid())
		{
			TargetMesh->ClearRenderTransformOverride();
		}
	}

	// The curve source can outlive the source, so its hooks are removed on their own.
	if (USkeletalMeshComponent* CurveSource = CurveSourceMesh.Get())
	{
		CurveSource->UnregisterOnBoneTransformsFinalizedDelegate(CurveSourceFinalizedHandle);
		if (CurveSource != SourceMesh.Get())
		{
			System.RemoveDependency(CurveSource, CurveSource->PrimaryComponentTick, FRigUnit_AnimNextPrePhysicsEvent::DefaultEventName, ESystemDependency::Prerequisite);
		}
	}

	// A source that is already gone took its tick function with it, and a mesh source's edge with it. A system
	// source's edge cannot be unhooked once the source is freed, hence the owner contract on TryCreate.
	if (USkeletalMeshComponent* Source = SourceMesh.Get())
	{
		Source->TransformUpdated.Remove(SourceTransformUpdatedHandle);
		System.RemoveDependency(Source, Source->PrimaryComponentTick, FRigUnit_AnimNextPrePhysicsEvent::DefaultEventName, ESystemDependency::Prerequisite);
	}
	else if (SourceSystem.IsValid() && !SourceOutputEventName.IsNone())
	{
		System.RemoveSystemEventDependency(FRigUnit_AnimNextPrePhysicsEvent::DefaultEventName, SourceSystem, SourceOutputEventName, ESystemDependency::Prerequisite);
	}

	if (BoundTargetImpl != nullptr)
	{
		BoundTargetImpl->UnbindPosePublisher(*this);
	}
	System.Reset();
}

bool FActorPosePublisher::IsValid() const
{
	if (!System.IsValid() || BoundTargetImpl == nullptr)
	{
		return false;
	}

	if (!bHasSource)
	{
		// A sourceless publisher is valid while the target's skinned implementation, which the system's output is bound
		// to, still renders from the system. The implementation can be replaced (an asset of another type) or have
		// another publisher installed over it.
		const FMeshEntityComponentImpl_Skinned* TargetImpl = GetSkinnedImpl(TargetMesh.Get());
		return TargetImpl != nullptr && TargetImpl->ExternalRenderOutputSystemRef == FUAFWeakSystemReference(System);
	}

	if (!SourceSceneGraphMesh.IsExplicitlyNull())
	{
		// The source can switch to another system (a stack change, a publisher installed or removed) without the
		// old one being freed, so the check is "still what the source renders from", not "still alive".
		verse::mesh_component* SourceMeshComponent = SourceSceneGraphMesh.Get();
		return SourceMeshComponent != nullptr && SourceSystem.IsValid() && GetRenderOutput(SourceMeshComponent).System == SourceSystem;
	}

	if (!CurveSourceMesh.IsExplicitlyNull() && !CurveSourceMesh.IsValid())
	{
		return false;
	}

	return SourceMesh.IsValid() || SourceSystem.IsValid();
}

#if WITH_EDITOR
void FActorPosePublisher::RunInitialTickInEditor() const
{
	System.RunInitialTickInEditor();
}
#endif

}
