// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AnimNode_RL5.h"

#include "Algo/StableSort.h"
#include "AnimNode_RL5Binding.h"
#include "Animation/AnimCurveElementFlags.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimInstanceProxy.h"
#include "Animation/AnimTrace.h"
#include "BoneContainer.h"
#include "Components/LODSyncComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Containers/ArrayView.h"
#include "DNA3Asset.h"
#include "DNA3AssetUserData.h"
#include "DNA3Module.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StreamableRenderAsset.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PlatformTime.h"
#include "LODSyncInterface.h"
#include "Logging/MessageLog.h"
#include "Logging/TokenizedMessage.h"
#include "Misc/App.h"
#include "Misc/AssertionMacros.h"
#include "Misc/UObjectToken.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RL5MeshMapping.h"
#include "RL5Module.h"
#include "RL5Residency.h"
#include "RL5Result.h"
#include "RL5RigInstance.h"
#include "RL5RigLogic.h"
#include "RL5SharedRig.h"
#include "Stats/Stats.h"
#include "UObject/UObjectBaseUtility.h"

#include <riglogic5/riglogic/RigInstance.h>

#include UE_INLINE_GENERATED_CPP_BY_NAME(AnimNode_RL5)

// A node's binding, from its first bind on:
// - A bind (game thread: the anim instance's initialization, every PreUpdate) follows the mesh, its attached asset, the
//   asset's residency and its rig, and tells the residency the mesh LOD in use once an update finds it real, none
//   before - on its slow path with the component and the mesh, on its fast return, at its key, the LOD alone -, or a
//   finer LOD the mesh's streaming requests beyond its resident ones in its place. Until a LOD is told no first use is
//   launched and the node passes its source pose through, unless a rig stands. It changes no standing rig: other
//   components' evaluations are in flight around it; its tell takes an ended first use, which stands no rig in their way,
//   and the bind falls to its slow path behind it and binds that rig. An outcome other than
//   the one that stands is applied and drops the instance; under the one that stands, the holder's mapping is taken into
//   the node's copy, the instance kept. Past LODThreshold the node keeps what it holds until the eviction delay runs out
//   behind LastEvaluatedSeconds.
// - The first evaluation behind a bind logs its outcome and makes the instance, where no reserve, retire or schedule of
//   the rig runs: the plugin makes those under an FRL5FrameEnd, behind the join of the component's evaluation. An
//   evaluation behind the rig's generation rebinds the instance; one that finds RigLOD retired goes to the first LOD the
//   rig holds resident.
// - The update past the threshold, LastEvaluatedSeconds older than the eviction delay, releases the binding: the proxy
//   calls no PreUpdate on a node past its threshold, so no bind runs beside it; the rig it lets go of is held by its
//   residency still, and the instance's end is covered by the join of the component, which stays in Components.
// Every member is written by the bind or by the evaluating thread, which the proxy never runs beside one another.
namespace UE::RL5Module::Private
{
	// A mesh LOD past a node's threshold, in the words the debug line and the log share.
	static FString DescribePastThreshold(int32 MeshLOD, int32 Threshold)
	{
		return FString::Printf(TEXT("mesh LOD %d is past LODThreshold %d"), MeshLOD, Threshold);
	}

	// What an update finds of its component's LOD.
	enum class EMeshLODFound : uint8
	{
		// No render decided it.
		Seed,
		// Forced by the owner's LOD Sync at auto, a driver or the component rendered within the engine's recently-rendered
		// window. The render thread writes a render time while the game thread ticks, so the render may have landed behind
		// this frame's LOD Sync tick, which then forced its placeholder; the frame's end waits for that render, so the LOD
		// Sync's next tick is the first sure to have forced the measured LOD: real from the next update that finds it so.
		Measured,
		Real,
	};

	// The forced LOD as an update finds it: Real unless the owner's LOD Sync writes it at auto - its ForcedLOD unset, the
	// component listed other than Disabled, a Drive entry resolved as the LOD Sync resolves its drivers, by name among the
	// owner's primitives that sync their LOD, and no console variable forcing a LOD. That LOD is the drivers' desired LOD,
	// a placeholder - their predicted LOD or a stale measured one, not always 0 - while no driver was rendered within the
	// engine's recently-rendered window. A ForcedLOD past the LOD Sync's LOD count, which it keeps private, falls back to
	// auto there and is Real here: the side that never withholds a stated LOD. Read on every update until the LOD is real:
	// the engine signals no change of a sync's components.
	static EMeshLODFound FindForcedMeshLOD(const USkinnedMeshComponent& Component)
	{
		const AActor* Owner = Component.GetOwner();
		const ULODSyncComponent* LODSync = Owner != nullptr ? Owner->FindComponentByClass<ULODSyncComponent>() : nullptr;
		if (LODSync == nullptr || LODSync->ForcedLOD >= 0)
		{
			return EMeshLODFound::Real;
		}
		const FName Name = Component.GetFName();
		const bool bSynced = LODSync->ComponentsToSync.ContainsByPredicate([Name](const FComponentSync& Sync) { return Sync.Name == Name && Sync.SyncOption != ESyncOption::Disabled; });
		if (!bSynced)
		{
			return EMeshLODFound::Real;
		}
		// The drivers as the LOD Sync resolves them: by name among the owner's primitives that sync their LOD.
		bool bDriven = false;
		bool bDriverRendered = false;
		Owner->ForEachComponent<UPrimitiveComponent>(false, [LODSync, &bDriven, &bDriverRendered](const UPrimitiveComponent* Primitive)
		{
			const FName PrimitiveName = Primitive->GetFName();
			if (Cast<ILODSyncInterface>(Primitive) != nullptr && LODSync->ComponentsToSync.ContainsByPredicate([PrimitiveName](const FComponentSync& Sync) { return Sync.Name == PrimitiveName && Sync.SyncOption == ESyncOption::Drive; }))
			{
				bDriven = true;
				bDriverRendered = bDriverRendered || Primitive->WasRecentlyRendered();
			}
		});
		if (!bDriven)
		{
			return EMeshLODFound::Real;
		}
		// Last: each lookup takes the console manager's lock. The engine reads r.SkeletalMeshForceLOD outside shipping
		// alone, where it registers it.
		const TCHAR* const ForcingVariables[] = {
			TEXT("r.ForceLOD"),
#if !UE_BUILD_SHIPPING
			TEXT("r.SkeletalMeshForceLOD"),
#endif
		};
		for (const TCHAR* VariableName : ForcingVariables)
		{
			const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(VariableName, false);
			if (Variable != nullptr && Variable->GetInt() >= 0)
			{
				return EMeshLODFound::Real;
			}
		}
		return Component.bRecentlyRendered || bDriverRendered ? EMeshLODFound::Measured : EMeshLODFound::Seed;
	}

	// The engine's LOD of the component as an update finds it: Real where none renders it - no mesh object once the
	// render state stands, or none can ever render - or it is forced, as FindForcedMeshLOD judges, or a render decided it.
	// Until a first render the measured LOD is a seed. A host that cannot render, a server among them, evaluates at the
	// component's LOD, its forced or minimum LOD where the game sets one: the LOD the pose's required bones follow.
	static EMeshLODFound FindMeshLOD(const USkinnedMeshComponent& Component)
	{
		if (Component.GetMeshObject() == nullptr && (!FApp::CanEverRender() || Component.IsRenderStateCreated()))
		{
			return EMeshLODFound::Real;
		}
		if (Component.GetForcedLOD() > 0)
		{
			return FindForcedMeshLOD(Component);
		}
		return Component.bRecentlyRendered ? EMeshLODFound::Real : EMeshLODFound::Seed;
	}
}

// A node's own work: its source pose is evaluated before the first of them starts.
DECLARE_CYCLE_STAT(TEXT("Bind Time"), STAT_RigLogic5_BindTime, STATGROUP_RigLogic5);
DECLARE_CYCLE_STAT(TEXT("Evaluate Time"), STAT_RigLogic5_EvaluateTime, STATGROUP_RigLogic5);
DECLARE_CYCLE_STAT(TEXT("Read Inputs Time"), STAT_RigLogic5_ReadInputsTime, STATGROUP_RigLogic5);
DECLARE_CYCLE_STAT(TEXT("Evaluate Rig Time"), STAT_RigLogic5_EvaluateRigTime, STATGROUP_RigLogic5);
DECLARE_CYCLE_STAT(TEXT("Write Pose Time"), STAT_RigLogic5_WritePoseTime, STATGROUP_RigLogic5);
DECLARE_CYCLE_STAT(TEXT("Write Curves Time"), STAT_RigLogic5_WriteCurvesTime, STATGROUP_RigLogic5);
// Summed over the nodes of a frame.
DECLARE_DWORD_COUNTER_STAT(TEXT("Evaluated Node Count"), STAT_RigLogic5_EvaluatedNodeCount, STATGROUP_RigLogic5);
DECLARE_DWORD_COUNTER_STAT(TEXT("Pass-Through Node Count"), STAT_RigLogic5_PassThroughNodeCount, STATGROUP_RigLogic5);
// The pass-through nodes whose mesh's mapping is not published yet, and, a defect each, those whose instance the rig
// refused to rebind, set at a LOD or evaluate.
DECLARE_DWORD_COUNTER_STAT(TEXT("Stale Evaluate Count"), STAT_RigLogic5_StaleEvaluateCount, STATGROUP_RigLogic5);
// The evaluations that found their rig LOD retired under them, a node not updated since the retire.
DECLARE_DWORD_COUNTER_STAT(TEXT("Evicted LOD Evaluate Count"), STAT_RigLogic5_EvictedLODEvaluateCount, STATGROUP_RigLogic5);
DECLARE_DWORD_COUNTER_STAT(TEXT("Written Joint Count"), STAT_RigLogic5_WrittenJointCount, STATGROUP_RigLogic5);
DECLARE_DWORD_COUNTER_STAT(TEXT("Written Morph Target Curve Count"), STAT_RigLogic5_WrittenMorphTargetCurveCount, STATGROUP_RigLogic5);
DECLARE_DWORD_COUNTER_STAT(TEXT("Written Animated Map Curve Count"), STAT_RigLogic5_WrittenAnimatedMapCurveCount, STATGROUP_RigLogic5);

FAnimNode_RL5::FAnimNode_RL5() = default;

FAnimNode_RL5::~FAnimNode_RL5() = default;

FAnimNode_RL5::FAnimNode_RL5(const FAnimNode_RL5& Other)
	: FAnimNode_Base(Other)
	, Source(Other.Source)
	, LODThreshold(Other.LODThreshold)
{
}

FAnimNode_RL5& FAnimNode_RL5::operator=(const FAnimNode_RL5& Other)
{
	FAnimNode_Base::operator=(Other);
	Source = Other.Source;
	LODThreshold = Other.LODThreshold;
	return *this;
}

bool FAnimNode_RL5::IsBound() const
{
	return Binding.IsValid() && Binding->IsBound();
}

int32 FAnimNode_RL5::GetRigLOD() const
{
	return IsBound() ? static_cast<int32>(Binding->RigLOD.Value) : INDEX_NONE;
}

void FAnimNode_RL5::Initialize_AnyThread(const FAnimationInitializeContext& Context)
{
	FAnimNode_Base::Initialize_AnyThread(Context);
	Source.Initialize(Context);
}

void FAnimNode_RL5::CacheBones_AnyThread(const FAnimationCacheBonesContext& Context)
{
	Source.CacheBones(Context);
	if (!Binding.IsValid())
	{
		return;
	}
	// Behind the source's CacheBones: the tag counts the node's own allocations alone.
	LLM_SCOPE_BYTAG(Animation_RigLogic5);
	// The engine's call behind every LOD change and recalculation of the required bones, a mesh swapped without an
	// initialization among them: the next PreUpdate's bind, on the game thread, which the engine never runs beside this,
	// finds a default key and binds whole.
	Binding->BindKey = FBinding::FBindKey();
	if (Binding->Holder.Mapping.IsValid())
	{
		Binding->CacheBoneIndices(Context.AnimInstanceProxy->GetRequiredBones(), FRL5MeshLOD{Context.AnimInstanceProxy->GetLODLevel()});
	}
	// The instance's LOD is the evaluation's to set: it may be at another generation of the rig until rebound.
	Binding->bPoseStale = true;
}

void FAnimNode_RL5::Update_AnyThread(const FAnimationUpdateContext& Context)
{
	GetEvaluateGraphExposedInputs().Execute(Context);
	Source.Update(Context);
	if (Binding.IsValid() && !IsLODEnabled(Context.AnimInstanceProxy) && Binding->Rig.IsValid() && Binding->HasOutlivedEvictionDelay(FPlatformTime::Seconds()))
	{
		Binding->ReleaseBinding(Context.AnimInstanceProxy);
	}
	TRACE_ANIM_NODE_VALUE(Context, TEXT("Bound"), IsBound());
	TRACE_ANIM_NODE_VALUE(Context, TEXT("Rig LOD"), Binding.IsValid() ? static_cast<int32>(Binding->RigLOD.Value) : 0);
}

void FAnimNode_RL5::OnInitializeAnimInstance(const FAnimInstanceProxy* InProxy, const UAnimInstance* InAnimInstance)
{
	LLM_SCOPE_BYTAG(Animation_RigLogic5);
	FAnimNode_Base::OnInitializeAnimInstance(InProxy, InAnimInstance);
	if (!Binding.IsValid())
	{
		Binding = MakeUnique<FBinding>();
	}
	Binding->bMeshLODIsReal = false;
	Binding->bMeshLODMeasured = false;
	// A mesh rebuilt in place re-initializes its components' anim instances: the one bind that reads its names and
	// reference rotations.
	Binding->Bind(InAnimInstance, ERL5NameCheck::Compare, GetLODThreshold());
}

void FAnimNode_RL5::PreUpdate(const UAnimInstance* InAnimInstance)
{
	if (!Binding.IsValid())
	{
		Binding = MakeUnique<FBinding>();
	}
	Binding->Bind(InAnimInstance, ERL5NameCheck::Skip, GetLODThreshold());
}

TOptional<FRL5MeshStreamingState> FAnimNode_RL5::FBinding::GetStreamingState(const USkeletalMesh& Mesh) const
{
#if WITH_DEV_AUTOMATION_TESTS
	if (TestStreamingState.IsSet())
	{
		return TestStreamingState;
	}
#endif
	// The game thread's copy, coherent there; cleared where the mesh has no render resources.
	return ToMeshStreamingState(Mesh.GetStreamableResourceState());
}

void FAnimNode_RL5::FBinding::Bind(const UAnimInstance* AnimInstance, ERL5NameCheck NameCheck, int32 Threshold)
{
	SCOPE_CYCLE_COUNTER(STAT_RigLogic5_BindTime);
	check(IsInGameThread());
	USkeletalMeshComponent* Component = AnimInstance != nullptr ? AnimInstance->GetSkelMeshComponent() : nullptr;
	USkeletalMesh* Mesh = Component != nullptr ? Component->GetSkeletalMeshAsset() : nullptr;
	const int32 MeshLOD = AnimInstance != nullptr ? AnimInstance->GetLODLevel() : 0;
	const bool bCompare = NameCheck == ERL5NameCheck::Compare;
	// An update's bind alone finds its LOD real: it runs behind its component's tick, which decides the frame's LOD ahead
	// of the animation. The initialization's runs outside a tick and reads the LOD of the tick before it, or the seed,
	// whatever forced LOD the tick behind it applies: it tells none.
	if (!bMeshLODIsReal && !bCompare && Component != nullptr)
	{
		using UE::RL5Module::Private::EMeshLODFound;
		const EMeshLODFound Found = UE::RL5Module::Private::FindMeshLOD(*Component);
		bMeshLODIsReal = Found == EMeshLODFound::Real || (Found == EMeshLODFound::Measured && bMeshLODMeasured);
		bMeshLODMeasured = bMeshLODMeasured || Found == EMeshLODFound::Measured;
	}
	EvictionDelaySeconds = FRL5Residency::GetEvictionDelaySeconds();
	BindSeconds = FPlatformTime::Seconds();
	// A bind that compares names does not wait: no later bind compares them.
	if (!bCompare && Threshold != INDEX_NONE && MeshLOD > Threshold && Rig.IsValid() && !HasOutlivedEvictionDelay(BindSeconds))
	{
		return;
	}
	// A real LOD's tell widens to a finer LOD the mesh's streaming asks; the LOD evaluated and the threshold's test stay the
	// update's.
	TOptional<FRL5MeshLOD> ToldLOD;
	if (bMeshLODIsReal)
	{
		ToldLOD.Emplace(LODToTellOf(FRL5MeshLOD{MeshLOD}, Mesh != nullptr ? GetStreamingState(*Mesh) : TOptional<FRL5MeshStreamingState>()));
	}

	FBindKey Key;
	Key.Mesh = Mesh;
	Key.MeshLOD = FRL5MeshLOD{MeshLOD};
	Key.Threshold = Threshold;
	Key.bMeshLODIsReal = bMeshLODIsReal;
	// The names a comparing bind reads are in no key. A key of no mesh is a bind's that left no holder; a holder held
	// with no mesh is not current all the same.
	if (!bCompare && Key.HasTheInputsOf(BindKey) && (!Holder.Mesh.IsValid() || (Mesh != nullptr && Holder.Mesh->IsCurrent(*Mesh, ERL5NameCheck::Skip))))
	{
		if (BindKey.bNoResidency)
		{
			return;
		}
		const UDNA3Asset* KeyedAsset = BindKey.Asset.ResolveObjectPtr();
		const TSharedPtr<FRL5Residency> Keyed = KeyedAsset != nullptr && KeyedAsset->GetImageGeneration() == BindKey.ImageGeneration ? BindKey.Residency.Pin() : TSharedPtr<FRL5Residency>();
		if (Keyed.IsValid() && Keyed->GetBindGeneration() == BindKey.Generation)
		{
			// A key past the threshold tells nothing: its slow path told nothing either.
			if (Threshold != INDEX_NONE && MeshLOD > Threshold)
			{
				return;
			}
			// A tell that takes an ended first use moves the generation: the slow path behind it binds the rig in this
			// PreUpdate.
			Keyed->KeepAlive(ToldLOD);
			if (Keyed->GetBindGeneration() == BindKey.Generation)
			{
				return;
			}
		}
	}

	// Past the fast returns: the scope runs on a rebind, never on a steady frame.
	LLM_SCOPE_BYTAG(Animation_RigLogic5);
	const UDNA3AssetUserData* UserData = Mesh != nullptr ? Mesh->GetAssetUserData<UDNA3AssetUserData>() : nullptr;
	UDNA3Asset* Asset = UserData != nullptr ? UserData->DNA3Asset.Get() : nullptr;
	Key.Asset = Asset;
	Key.ImageGeneration = Asset != nullptr ? Asset->GetImageGeneration() : 0u;
	URL5SharedRigs* Rigs = GEngine != nullptr ? GEngine->GetEngineSubsystem<URL5SharedRigs>() : nullptr;
	rl5::Result NewRigResult;
	TSharedPtr<FRL5SharedRig> NewRig;
	FRL5PublishedMapping NewHolder;
	EPassThrough NewPassThrough = EPassThrough::None;
	TSharedPtr<FRL5Residency> Residency;
	if (Mesh == nullptr)
	{
		NewPassThrough = EPassThrough::NoMesh;
	}
	else if (UserData == nullptr)
	{
		NewPassThrough = EPassThrough::NoUserData;
	}
	else if (Asset == nullptr)
	{
		NewPassThrough = EPassThrough::NoAsset;
	}
	else if (Rigs == nullptr)
	{
		NewPassThrough = EPassThrough::NoSharedRigs;
	}
	else if (Residency = Rigs->GetResidency(*Asset); !Residency.IsValid())
	{
		NewPassThrough = EPassThrough::ImageRefused;
	}
	else if (Threshold != INDEX_NONE && MeshLOD > Threshold)
	{
		NewPassThrough = EPassThrough::PastLODThreshold;
	}
	else
	{
		// Told first: it may take an ended first use, whose rig the TakeRig behind it hands out, or launch the task whose
		// rig a later take hands out.
		Residency->KeepAlive(ToldLOD, Component, Mesh);
		const FRL5RigResult Taken = Residency->TakeRig();
		NewRig = Taken.Rig;
		NewRigResult = Taken.Result;
		if (!NewRig.IsValid())
		{
			if (Taken.Fetch == ERL5ImageFetch::Pending)
			{
				NewPassThrough = EPassThrough::ImagePending;
			}
			else if (Taken.Fetch == ERL5ImageFetch::Failed)
			{
				NewPassThrough = EPassThrough::ImageNotFetched;
			}
			else
			{
				// No rig asked for behind a fetch that brought every unit: the gate refused them.
				NewPassThrough = NewRigResult ? EPassThrough::ImageRefused : EPassThrough::RigRefused;
			}
		}
		else
		{
			NewHolder = NewRig->GetMapping(*Mesh, NameCheck);
			if (!NewHolder.Mapping.IsValid() && NewHolder.Mesh != Holder.Mesh)
			{
				Residency->AdvanceBindGeneration();
			}
			if (!NewHolder.Mapping.IsValid())
			{
				NewPassThrough = NewHolder.bNoNames ? EPassThrough::NoNames : EPassThrough::MappingPending;
			}
			else if (!NewHolder.IsSkeletonInRigFrame())
			{
				NewPassThrough = EPassThrough::SkeletonRefused;
			}
		}
	}

	// None for no mesh: the engine evaluates no component without one, so no evaluation logs it.
	const FName MeshName = Mesh != nullptr ? Mesh->GetFName() : NAME_None;
	// An outcome of no residency for another reason - no shared rigs, no image - is found whole at every bind.
	Key.bNoResidency = Mesh == nullptr || UserData == nullptr || Asset == nullptr;
	Key.Residency = Residency;
	Key.Generation = Residency.IsValid() ? Residency->GetBindGeneration() : 0u;
	BindKey = Key;
	if (NewRig == Rig && NewHolder.Mesh == Holder.Mesh && NewPassThrough == PassThrough && NewRigResult == RigResult && MeshName == OutcomeMeshName)
	{
		// A publish moves its residency's bind generation, so the bind behind it comes here: the holder's mapping is
		// taken, and a publish never takes one back.
		if (Holder.Mapping != NewHolder.Mapping)
		{
			const uint64 StartCycles = StartTestClock();
			LetGo(NewHolder);
			Holder = MoveTemp(NewHolder);
			EvictedBelowLOD = FRL5RigLOD();
			bPoseStale = true;
			ForTestRecord([StartCycles](FEvaluationRecord& Record)
			{
				++Record.NumSwaps;
				Record.SwapSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
			});
		}
		else
		{
			Holder = MoveTemp(NewHolder);
		}
		return;
	}
	// The eviction delay runs from the bind that takes the rig until an evaluation within the threshold copies its clock.
	if (NewRig.IsValid() && NewRig != Rig)
	{
		LastEvaluatedSeconds = BindSeconds;
	}
	ApplyOutcome(FRL5MeshLOD{MeshLOD}, MeshName, NewRig, NewHolder, NewPassThrough, NewRigResult);
#if WITH_EDITOR
	// The person's channel: the editor's load errors, behind tokens of the mesh and the asset. The log's own line is
	// the evaluation's. A skeleton refused is the pair's entry, written with its verdict. A mesh carrying no DNA3 asset
	// is the author's to cure, here alone: a dedicated server loads no asset user data.
	const bool bRigRefused = PassThrough == EPassThrough::RigRefused;
	if (bRigRefused || PassThrough == EPassThrough::NoUserData || PassThrough == EPassThrough::NoAsset)
	{
		FMessageLog LoadErrors(TEXT("LoadErrors"));
		LoadErrors.SuppressLoggingToOutputLog(true);
		const TSharedRef<FTokenizedMessage> Entry = LoadErrors.Warning();
		if (bRigRefused)
		{
			Entry->AddToken(FUObjectToken::Create(Mesh))
				->AddToken(FTextToken::Create(FText::FromString(TEXT("RigLogic 5 node passing the source pose through: ") + DescribePassThrough(FRL5MeshLOD{MeshLOD}, Threshold))))
				->AddToken(FUObjectToken::Create(Asset));
		}
		else if (PassThrough == EPassThrough::NoUserData)
		{
			Entry->AddToken(FTextToken::Create(FText::FromString(TEXT("A RigLogic 5 node drives the rig of the DNA3 asset its mesh carries, and the mesh"))))
				->AddToken(FUObjectToken::Create(Mesh))
				->AddToken(FTextToken::Create(FText::FromString(TEXT("has no DNA3 Data: on it the node passes the pose through. Add DNA3 Data to the mesh's Asset User Data and pick the DNA3 asset in it."))));
		}
		else
		{
			Entry->AddToken(FTextToken::Create(FText::FromString(TEXT("A RigLogic 5 node drives the rig of the DNA3 asset its mesh carries, and the DNA3 Data of the mesh"))))
				->AddToken(FUObjectToken::Create(Mesh))
				->AddToken(FTextToken::Create(FText::FromString(TEXT("names no DNA3 asset: on it the node passes the pose through. Pick the DNA3 asset in the mesh's DNA3 Data."))));
		}
	}
#endif
}

FAnimNode_RL5::FBinding::~FBinding()
{
	LetGo(FRL5PublishedMapping());
}

void FAnimNode_RL5::FBinding::LetGo(const FRL5PublishedMapping& Keep)
{
	if (Rig.IsValid() && (Holder.Mesh != Keep.Mesh || Holder.Mapping != Keep.Mapping))
	{
		FRL5Residency::ReleaseOnAWorker(*Rig, Holder.Mesh != Keep.Mesh ? MoveTemp(Holder.Mesh) : nullptr, Holder.Mapping != Keep.Mapping ? MoveTemp(Holder.Mapping) : nullptr);
	}
}

void FAnimNode_RL5::FBinding::ReleaseBinding(const FAnimInstanceProxy* Proxy)
{
	BindKey = FBindKey();
	ApplyOutcome(FRL5MeshLOD{Proxy->GetLODLevel()}, OutcomeMeshName, nullptr, FRL5PublishedMapping(), EPassThrough::PastLODThreshold, rl5::Result());
}

bool FAnimNode_RL5::FBinding::HasOutlivedEvictionDelay(double NowSeconds) const
{
	return NowSeconds - LastEvaluatedSeconds >= EvictionDelaySeconds;
}

void FAnimNode_RL5::FBinding::ApplyOutcome(FRL5MeshLOD MeshLOD, FName MeshName, const TSharedPtr<FRL5SharedRig>& NewRig, const FRL5PublishedMapping& NewHolder,
	EPassThrough NewPassThrough, const rl5::Result& NewRigResult)
{
	// A node with a mapping is bound to a rig.
	LetGo(NewHolder);
	// The instance the next evaluation makes holds no input another rig or mesh set. It ends here, as at the node's
	// destruction, never on the release, whose tasks run at any time: the library admits no end of an instance beside its
	// rig's reserve, schedule or retire, which a frame end runs, and this thread is never inside one.
	Instance.Reset();
	OutcomeMeshName = MeshName;
	Rig = NewRig;
	Holder = NewHolder;
	OutcomeMeshLOD = MeshLOD;
	PassThrough = NewPassThrough;
	RigResult = NewRigResult;
	Outputs.Reset();
	Inputs.Reset();
	EvictedBelowLOD = FRL5RigLOD();
	bPoseStale = true;
	bOutcomeLogged = false;
}

bool FAnimNode_RL5::FBinding::IsBound() const
{
	return PassThrough == EPassThrough::None && Rig.IsValid();
}

void FAnimNode_RL5::FBinding::MakeInstance()
{
	if (!IsBound())
	{
		return;
	}
	const uint64 StartCycles = StartTestClock();
	Instance = FRL5RigInstance::Create(Rig->GetRigLogic(), 1);
	ForTestRecord([StartCycles](FEvaluationRecord& Record)
	{
		++Record.NumCreates;
		Record.CreateSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
	});
}

void FAnimNode_RL5::FBinding::LogOutcome(int32 Threshold) const
{
	const FString On = OutcomeMeshName.ToString();
	if (IsBound())
	{
		UE_LOGF(LogRL5, Verbose, "%ls: RigLogic 5 node bound: rig LOD count %u; LOD 0 %ls", *On, Holder.Mapping->GetNumLODs(), *DescribeOutputs(FRL5RigLOD()));
	}
	else if (PassThrough == EPassThrough::RigRefused)
	{
		UE_LOGF(LogRL5, Warning, "%ls: RigLogic 5 node passing the source pose through: %ls", *On, *DescribePassThrough(OutcomeMeshLOD, Threshold));
	}
	else
	{
		UE_LOGF(LogRL5, Verbose, "%ls: RigLogic 5 node passing the source pose through: %ls", *On, *DescribePassThrough(OutcomeMeshLOD, Threshold));
	}
}

bool FAnimNode_RL5::FBinding::CachePose(FAnimInstanceProxy* Proxy)
{
	const uint64 StartCycles = StartTestClock();
	// The joints listed here are read behind this guard alone: stale until it and the LOD pass.
	bPoseStale = true;
	const int32 HighestSlot = CacheBoneIndices(Proxy->GetRequiredBones(), FRL5MeshLOD{Proxy->GetLODLevel()});
	const int32 NumNeutral = Rig->GetRigLogic().GetValues(rl5::AddressSpace::Transform).Num();
	const int32 NumDeltas = Instance->GetValues(rl5::AddressSpace::Transform).Num();
	const bool bHeld = HighestSlot == INDEX_NONE
		|| (HighestSlot < NumNeutral && rl5::address(static_cast<rl5::Slot>(HighestSlot), 0, Instance->GetLibraryInstance().laneStride()) < static_cast<std::size_t>(NumDeltas));
	// No LOD is set behind the guard's refusal.
	const rl5::Result Set = bHeld ? Instance->GetLibraryInstance().setLOD(0u, RigLOD.Value) : rl5::Result();
	ForTestRecord([StartCycles](FEvaluationRecord& Record)
	{
		++Record.NumCachePoses;
		Record.CachePoseSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
	});
	// A mapping made against this rig lists no slot past its values, which never shrink, and an instance at the rig's
	// generation holds every slot of them: a joint past either is a defect, said once, behind which the source pose is
	// passed through.
	if (!ensureMsgf(bHeld, TEXT("a RigLogic 5 pose's joints reach Transform slot %d, past the rig's %d values or its instance's %d"), HighestSlot, NumNeutral, NumDeltas))
	{
		return false;
	}
	// No input reaches a refusal - the lane is the instance's one, the instance is at the rig's generation (the caller
	// rebinds it first), the mapping's LOD is below the rig's number of LODs: one is a defect, said once, behind which the source
	// pose is passed through.
	if (!ensureMsgf(static_cast<bool>(Set), TEXT("a RigLogic 5 rig instance refused lane 0 at rig LOD %u: %s"), RigLOD.Value, *UE::RL5Module::Private::DescribeResult(Set)))
	{
		return false;
	}
	bPoseStale = false;
	return true;
}

int32 FAnimNode_RL5::FBinding::CacheBoneIndices(const FBoneContainer& RequiredBones, FRL5MeshLOD MeshLOD)
{
	RigLOD = FRL5RigLOD{FMath::Max(Holder.Mapping->GetRigLOD(MeshLOD, &Rig->GetLODLimit()).Value, FMath::Min(EvictedBelowLOD.Value, Holder.Mapping->GetNumLODs() - 1u))};
	const TArray<FRL5JointMapping>& Joints = Holder.Mapping->GetLOD(RigLOD).Joints;
	Outputs.Reset();
	Inputs.Reset();
	NumWrittenOnBone.Reset();
	NumWrittenOnBone.SetNumZeroed(RequiredBones.GetCompactPoseNumBones());
	OrderedOutputs.Reset();
	int32 HighestSlot = INDEX_NONE;
	for (const FRL5JointMapping& Joint : Joints)
	{
		const FCompactPoseBoneIndex Bone = RequiredBones.MakeCompactPoseIndex(Joint.Bone);
		if (!Bone.IsValid())
		{
			continue;
		}
		if (Joint.Written != 0)
		{
			const uint64 Pass = static_cast<uint64>(NumWrittenOnBone[Bone.GetInt()]++);
			OrderedOutputs.Emplace((Pass << 16) | Joint.Written, FPoseJoint{Bone, Joint.Base, Joint.Written});
		}
		if (Joint.Read != 0)
		{
			Inputs.Add({Bone, Joint.Base, Joint.Read});
		}
		HighestSlot = FMath::Max(HighestSlot, static_cast<int32>(Joint.Base) + FRL5JointMapping::NumAttributes - 1);
	}
	// Stable: a key's joints stay in the mapping's order.
	Algo::StableSortBy(OrderedOutputs, [](const TPair<uint64, FPoseJoint>& Each) { return Each.Key; });
	Outputs.Reserve(OrderedOutputs.Num());
	for (const TPair<uint64, FPoseJoint>& Each : OrderedOutputs)
	{
		Outputs.Add(Each.Value);
	}
	return HighestSlot;
}

void FAnimNode_RL5::Evaluate_AnyThread(FPoseContext& Output)
{
	DECLARE_SCOPE_HIERARCHICAL_COUNTER_ANIMNODE(Evaluate_AnyThread)
	TRACE_CPUPROFILER_EVENT_SCOPE(FAnimNode_RL5::Evaluate_AnyThread);

	Source.Evaluate(Output);
	if (!Binding.IsValid())
	{
		INC_DWORD_STAT(STAT_RigLogic5_PassThroughNodeCount);
		return;
	}
	FBinding& Bound = *Binding;
	// Past the threshold the node keeps what it holds; its update lets it go.
	if (!IsLODEnabled(Output.AnimInstanceProxy))
	{
		if (!Bound.bOutcomeLogged)
		{
			Bound.LogOutcome(GetLODThreshold());
			Bound.bOutcomeLogged = true;
		}
		INC_DWORD_STAT(STAT_RigLogic5_PassThroughNodeCount);
		return;
	}
	Bound.LastEvaluatedSeconds = Bound.BindSeconds;
	// An additive pose holds deltas, where the rig writes whole joint values.
	if (Output.ExpectsAdditivePose())
	{
		if (!Bound.bAdditiveLogged)
		{
			UE_LOGF(LogRL5, Warning, "%ls: RigLogic 5 node passing the source pose through: the pose it evaluates is additive", *Bound.OutcomeMeshName.ToString());
			Bound.bAdditiveLogged = true;
		}
		INC_DWORD_STAT(STAT_RigLogic5_PassThroughNodeCount);
		return;
	}

	if (!Bound.bOutcomeLogged)
	{
		Bound.LogOutcome(GetLODThreshold());
		Bound.bOutcomeLogged = true;
	}
	// A steady evaluation pays this one test; the instance is made in the branch it does not take.
	if (!Bound.Instance.IsValid())
	{
		Bound.MakeInstance();
		if (!Bound.Instance.IsValid())
		{
			if (Bound.PassThrough == FBinding::EPassThrough::MappingPending)
			{
				INC_DWORD_STAT(STAT_RigLogic5_StaleEvaluateCount);
			}
			INC_DWORD_STAT(STAT_RigLogic5_PassThroughNodeCount);
			return;
		}
	}
	const FRL5RigLogic& RigLogic = Bound.Rig->GetRigLogic();
	FRL5RigInstance& Instance = *Bound.Instance;
	if (Instance.GetLibraryInstance().generation() != RigLogic.GetLibraryRig().generation())
	{
		// The instance is this rig's and not null: only a defect refuses it a rebind or an evaluation, and the source
		// pose is passed through.
		const uint64 StartCycles = Bound.StartTestClock();
		const rl5::Result Rebound = RigLogic.Rebind(Instance);
		Bound.ForTestRecord([StartCycles](FBinding::FEvaluationRecord& Record)
		{
			++Record.NumRebinds;
			Record.RebindSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
		});
		if (!ensureMsgf(static_cast<bool>(Rebound), TEXT("a RigLogic 5 rig refused to rebind its instance: %s"), *UE::RL5Module::Private::DescribeResult(Rebound)))
		{
			INC_DWORD_STAT(STAT_RigLogic5_StaleEvaluateCount);
			INC_DWORD_STAT(STAT_RigLogic5_PassThroughNodeCount);
			return;
		}
		Bound.bPoseStale = true;
	}
	if (Bound.bPoseStale && !Bound.CachePose(Output.AnimInstanceProxy))
	{
		INC_DWORD_STAT(STAT_RigLogic5_StaleEvaluateCount);
		INC_DWORD_STAT(STAT_RigLogic5_PassThroughNodeCount);
		return;
	}
	SCOPE_CYCLE_COUNTER(STAT_RigLogic5_EvaluateTime);

	const FRL5MeshMapping& Mapped = *Bound.Holder.Mapping;
	const uint32 LaneStride = Instance.GetLibraryInstance().laneStride();
	// Read at the listed joints alone, inside both by the cached pose's guard.
	const float* const Neutral = RigLogic.GetValues(rl5::AddressSpace::Transform).GetData();
	float* const Transforms = Instance.GetValues(rl5::AddressSpace::Transform).GetData();
	const auto ReadAndEvaluate = [&Bound, &Instance, &Output, &Mapped, &RigLogic, LaneStride, Neutral, Transforms]()
	{
		const uint64 ReadCycles = Bound.StartTestClock();
		{
			SCOPE_CYCLE_COUNTER(STAT_RigLogic5_ReadInputsTime);
			const FPoseContext& Input = Output;
			Mapped.ReadControls(Input.Curve, Instance.GetValues(rl5::AddressSpace::Control), LaneStride, ERL5ControlRange::Clamped);
			Mapped.ReadMasks(Input.Curve, Instance.GetValues(rl5::AddressSpace::Mask), LaneStride);
			for (const FBinding::FPoseJoint& Joint : Bound.Inputs)
			{
				FRL5MeshMapping::Decompose(Joint.Base, Joint.Attributes, Input.Pose[Joint.Bone], Neutral, Transforms, LaneStride);
			}
		}
		const uint64 EvaluateCycles = Bound.StartTestClock();
		rl5::Result Evaluated;
		{
			SCOPE_CYCLE_COUNTER(STAT_RigLogic5_EvaluateRigTime);
			Evaluated = RigLogic.Evaluate(Instance);
		}
		Bound.ForTestRecord([ReadCycles, EvaluateCycles](FBinding::FEvaluationRecord& Record)
		{
			Record.ReadInputsSeconds += FPlatformTime::ToSeconds64(EvaluateCycles - ReadCycles);
			Record.EvaluateRigSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - EvaluateCycles);
		});
		return Evaluated;
	};

	rl5::Result Evaluated = ReadAndEvaluate();
	// A retire under a node not updated since took RigLOD: a stated outcome, not a defect. The node goes to the first LOD
	// the rig holds resident and evaluates there; where none is, the source pose passes. A LOD resident() answered Ok
	// for is refused by SetLOD only behind a defect, which CachePose's ensure names.
	if (Evaluated.status == rl5::Status::NotResident)
	{
		INC_DWORD_STAT(STAT_RigLogic5_EvictedLODEvaluateCount);
		uint32 Resident = Bound.RigLOD.Value + 1u;
		while (Resident <= RigLogic.GetLibraryRig().lods().last && !RigLogic.GetLibraryRig().resident(Resident))
		{
			++Resident;
		}
		if (Resident > RigLogic.GetLibraryRig().lods().last || Resident >= Mapped.GetNumLODs() || Resident > Bound.Rig->GetLODLimit().Max)
		{
			INC_DWORD_STAT(STAT_RigLogic5_PassThroughNodeCount);
			return;
		}
		Bound.EvictedBelowLOD = FRL5RigLOD{Resident};
		if (!Bound.CachePose(Output.AnimInstanceProxy))
		{
			INC_DWORD_STAT(STAT_RigLogic5_StaleEvaluateCount);
			INC_DWORD_STAT(STAT_RigLogic5_PassThroughNodeCount);
			return;
		}
		Evaluated = ReadAndEvaluate();
		if (Evaluated.status == rl5::Status::NotResident)
		{
			INC_DWORD_STAT(STAT_RigLogic5_PassThroughNodeCount);
			return;
		}
	}
	if (!ensureMsgf(static_cast<bool>(Evaluated), TEXT("a RigLogic 5 rig refused to evaluate its instance: %s"), *UE::RL5Module::Private::DescribeResult(Evaluated)))
	{
		INC_DWORD_STAT(STAT_RigLogic5_StaleEvaluateCount);
		INC_DWORD_STAT(STAT_RigLogic5_PassThroughNodeCount);
		return;
	}

	const FRL5LODMapping& LOD = Mapped.GetLOD(Bound.RigLOD);
	const uint64 PoseCycles = Bound.StartTestClock();
	{
		SCOPE_CYCLE_COUNTER(STAT_RigLogic5_WritePoseTime);
		for (const FBinding::FPoseJoint& Joint : Bound.Outputs)
		{
			FRL5MeshMapping::Compose(Joint.Base, Joint.Attributes, Neutral, Transforms, LaneStride, Output.Pose[Joint.Bone]);
		}
	}
	const uint64 CurvesCycles = Bound.StartTestClock();
	{
		SCOPE_CYCLE_COUNTER(STAT_RigLogic5_WriteCurvesTime);
		const FRL5RigInstance& Values = Instance;
		FRL5MeshMapping::WriteCurves(LOD.MorphTargets, Values.GetValues(rl5::AddressSpace::BlendShapeWeight), LaneStride, UE::Anim::ECurveElementFlags::MorphTarget, Output.Curve);
		FRL5MeshMapping::WriteCurves(LOD.AnimatedMaps, Values.GetValues(rl5::AddressSpace::AnimatedMap), LaneStride, UE::Anim::ECurveElementFlags::Material, Output.Curve);
	}
	Bound.ForTestRecord([&Bound, &LOD, PoseCycles, CurvesCycles](FBinding::FEvaluationRecord& Record)
	{
		Record.WritePoseSeconds += FPlatformTime::ToSeconds64(CurvesCycles - PoseCycles);
		Record.WriteCurvesSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - CurvesCycles);
		++Record.NumEvaluations;
		Record.NumWrittenJoints += static_cast<uint64>(Bound.Outputs.Num());
		Record.NumWrittenMorphTargetCurves += static_cast<uint64>(LOD.MorphTargets.Num());
		Record.NumWrittenAnimatedMapCurves += static_cast<uint64>(LOD.AnimatedMaps.Num());
	});

	INC_DWORD_STAT(STAT_RigLogic5_EvaluatedNodeCount);
	INC_DWORD_STAT_BY(STAT_RigLogic5_WrittenJointCount, Bound.Outputs.Num());
	INC_DWORD_STAT_BY(STAT_RigLogic5_WrittenMorphTargetCurveCount, LOD.MorphTargets.Num());
	INC_DWORD_STAT_BY(STAT_RigLogic5_WrittenAnimatedMapCurveCount, LOD.AnimatedMaps.Num());
}

void FAnimNode_RL5::GatherDebugData(FNodeDebugData& DebugData)
{
	FString DebugLine = DebugData.GetNodeName(this);
	// The mesh LOD from where the proxy takes it: RigLOD and the pose joints are an evaluation's to write.
	const int32 MeshLOD = DebugData.AnimInstance->GetLODLevel();
	const int32 Threshold = GetLODThreshold();
	if (!IsBound())
	{
		DebugLine += FString::Printf(TEXT("(passing the source pose through: %s)"), Binding.IsValid() ? *Binding->DescribePassThrough(FRL5MeshLOD{MeshLOD}, Threshold) : TEXT("not bound yet"));
	}
	else if (Threshold != INDEX_NONE && MeshLOD > Threshold)
	{
		DebugLine += FString::Printf(TEXT("(passing the source pose through: %s)"), *UE::RL5Module::Private::DescribePastThreshold(MeshLOD, Threshold));
	}
	else
	{
		const FRL5RigLOD LOD = Binding->Holder.Mapping->GetRigLOD(FRL5MeshLOD{MeshLOD}, &Binding->Rig->GetLODLimit());
		DebugLine += FString::Printf(TEXT("(bound: rig LOD %u of %u %s)"), LOD.Value, Binding->Holder.Mapping->GetNumLODs(), *Binding->DescribeOutputs(LOD));
	}
	DebugData.AddDebugItem(DebugLine);
	Source.GatherDebugData(DebugData);
}

FString FAnimNode_RL5::FBinding::DescribePassThrough(FRL5MeshLOD MeshLOD, int32 Threshold) const
{
	switch (PassThrough)
	{
	case EPassThrough::NoMesh:
		return TEXT("the component has no skeletal mesh");
	case EPassThrough::NoUserData:
		return TEXT("no DNA3 asset user data on the mesh");
	case EPassThrough::NoAsset:
		return TEXT("the mesh's DNA3 asset user data names no asset");
	case EPassThrough::NoSharedRigs:
		return TEXT("the engine has no shared rigs subsystem");
	case EPassThrough::ImageRefused:
		return TEXT("the DNA3 asset's image did not pass its gates: the log's error line on the asset says why");
	case EPassThrough::PastLODThreshold:
		if (Threshold != INDEX_NONE && MeshLOD.Value > Threshold)
		{
			return UE::RL5Module::Private::DescribePastThreshold(MeshLOD.Value, Threshold);
		}
		return FString::Printf(TEXT("holds nothing since mesh LOD %d; asked again at the next mesh LOD change toward detail"), OutcomeMeshLOD.Value);
	case EPassThrough::ImagePending:
		return TEXT("the DNA3 asset's rig is being made");
	case EPassThrough::MappingPending:
		return TEXT("the mesh's mapping is being made");
	case EPassThrough::ImageNotFetched:
		return TEXT("the DNA3 asset's image did not arrive");
	case EPassThrough::RigRefused:
		return TEXT("the rig was refused: ") + UE::RL5Module::Private::DescribeResult(RigResult);
	case EPassThrough::SkeletonRefused:
		return FString::Printf(TEXT("the skeleton is not in the rig's joint frame: in the reference pose more than half of the %d bones compared are turned %.3f degrees or more from their joints' neutral rotations, past the bound of %.2f"),
			Holder.SkeletonFrame->NumComparedJoints, Holder.SkeletonFrame->ReferenceAngle, FRL5SkeletonFrame::MaxReferenceAngle);
	case EPassThrough::NoNames:
		return TEXT("no names map the mesh: the image holds none and the mesh no cooked names record that fits; the log's error line on the mesh says why");
	default:
		return TEXT("not bound yet");
	}
}

FString FAnimNode_RL5::FBinding::DescribeOutputs(FRL5RigLOD LOD) const
{
	const FRL5LODMapping& Mapped = Holder.Mapping->GetLOD(LOD);
	int32 NumWrittenJoints = 0;
	for (const FRL5JointMapping& Joint : Mapped.Joints)
	{
		NumWrittenJoints += Joint.Written != 0 ? 1 : 0;
	}
	return FString::Printf(TEXT("writes %d joints, %d morph target curves, %d animated map curves"), NumWrittenJoints, Mapped.MorphTargets.Num(), Mapped.AnimatedMaps.Num());
}
