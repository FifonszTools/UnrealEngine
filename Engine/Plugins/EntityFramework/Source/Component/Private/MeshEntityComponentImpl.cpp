// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshEntityComponentImpl.h"

#include "Assets/AssetTypes.h"
#include "AutoRTFM.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementVisibilityColumns.h"
#include "EntityComponentHitProxy.h"
#include "ExecutionEngine.h"
#include "MeshComponentHelper.h"
#include "MeshEntityComponent.h"
#include "ObjectCacheEventSink.h"
#include "PrimitiveSceneProxyDesc.h"
#include "SceneInterface.h"
#include "StateStream/StateStreamPrimitiveUtils.h"
#include "TransformEntityComponent.h"
#include "PSOPrecacheMaterial.h"
#include "ContentStreaming.h"
#include "Engine/StaticMesh.h"
#include "UObject/UObjectGlobals.h"

#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
bool bGEnableMeshComponentPSOSupport = true;
FAutoConsoleVariableRef CVarEnableVerseParameterizedMeshReflection(
	TEXT("SceneGraph.EnableMeshComponentPSOSupport"),
	bGEnableMeshComponentPSOSupport,
	TEXT("Enable PSO support for scene graph mesh components (true/false)")
);
#endif

//----------------------------------------------------------------------//
// FMeshEntityComponentImpl
//----------------------------------------------------------------------//

bool FMeshEntityComponentImpl::IsAddedToWorld() const
{
	return ProxyState != ProxyCreationState::None;
}

void FMeshEntityComponentImpl::OnOwnerBeginDestroy()
{
	if (StreamingState.IsAttachedToStreamingManager())
	{
		IStreamingManager::Get().NotifyPrimitiveDetached(this);
	}

#if WITH_EDITOR
	FObjectCacheEventSink::NotifyRenderStateChanged_Concurrent(this);
#endif

	// If we're still attached we must wait for on render command fence to run,
	// this'll indicates the scene primitive has been fully removed and there's no
	// hazard left with the shared data in FPrimitiveSceneData
	//
	// A more efficient implementation would take care of this by batching removals
	// and protecting all of them with a shared fence and avoid the busy wait by
	// using IsFenceComplete() in a periodically run system update function.

	// Use a fence to keep track of when the rendering thread executes this scene detachment.
	RenderCommandFence.BeginFence();
}

bool FMeshEntityComponentImpl::IsReadyForOwnerFinishDestroy() const
{
	// Don't allow the owner to be purged until our pending scene detachments have completed.
	return RenderCommandFence.IsFenceComplete() && (PrimitiveSceneData.AttachmentCounter.GetValue() == 0);
}

void FMeshEntityComponentImpl::OnOwnerFinishDestroy()
{
	// The detach fence has cleared so we better not be attached to the scene.
	check(PrimitiveSceneData.AttachmentCounter.GetValue() == 0);
}

void FMeshEntityComponentImpl::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObjects(OverrideMaterials);
}

void FMeshEntityComponentImpl::EnsureOverrideMaterialsReady()
{
	for (verse::material* Material : OverrideMaterials)
	{
		if (Material)
		{
			// A material without an internal MID still needs its asset resolved; InitializeMID alone would early-out.
			Material->Get();
			Material->InitializeMID();
		}
	}
}

void FMeshEntityComponentImpl::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(FMeshEntityComponentImpl));
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(OverrideMaterials.GetAllocatedSize());

	if (PrimitiveSceneData.SceneProxy)
	{
		CumulativeResourceSize.AddDedicatedSystemMemoryBytes(PrimitiveSceneData.SceneProxy->GetMemoryFootprint());
	}
}

void FMeshEntityComponentImpl::RegisterRenderProxyUpdate()
{
	UWorldExecutionSubsystem* ExecutionSubSystem = UWorld::GetSubsystem<UWorldExecutionSubsystem>(GetWorldChecked());
	if (ensure(ExecutionSubSystem))
	{
		UpdateRenderProxySignal = ExecutionSubSystem->GetEndFrame()->RegisterSyncNode(FName("RenderProxyUpdate"), true);
		FUpdateDependencies RenderProxyDeps;
		RenderProxyDeps.SignaledBy.Add(UpdateRenderProxySignal);
		RenderProxyUpdate = ExecutionSubSystem->GetEndFrame()->RegisterFunction([this](float DeltaTime) { UpdateRenderProxy(DeltaTime); }, RenderProxyDeps);

		// Gate the transform update on the transform-changed connector through a signal propagation dependency (no graph merge),
		// anchored to the EndFrame window so a signal raised at any earlier point of the frame is consumed this frame.
		verse::entity* OwningEntity = GetEntity();
		verse::transform_component* TransformComponent = OwningEntity ? OwningEntity->GetComponentByType<verse::transform_component>() : nullptr;
		if (TransformComponent)
		{
			FUpdateDependencies TransformUpdateDeps;
			TransformUpdateDeps.SignaledBy.Add(TransformComponent->GetTransformChangedConnector());
			RenderProxyTransformUpdate = ExecutionSubSystem->GetEndFrame()->RegisterFunction([this](float DeltaTime) { UpdateRenderProxyTransform(DeltaTime); }, TransformUpdateDeps);
		}
	}
}

void FMeshEntityComponentImpl::AddToWorld()
{
	RegisterRenderProxyUpdate();

	check(ProxyState == ProxyCreationState::None);
	check(!PrimitiveSceneData.SceneProxy);

	if (UObject* Asset = GetUEAsset())
	{
		ProxyState = ProxyCreationState::Pending;
		CreateRenderState(nullptr);
		ProxyState = ProxyCreationState::Created;

		//@todo-ec: Add to texture streaming manager
	}
}

void FMeshEntityComponentImpl::RemoveFromWorld()
{
	DestroyRenderState();

	if (StreamingState.IsAttachedToStreamingManager())
	{
		IStreamingManager::Get().NotifyPrimitiveDetached(this);
	}

	ProxyState = ProxyCreationState::None;

	UnregisterRenderProxyUpdate();
}

void FMeshEntityComponentImpl::BeginSimulation()
{
}

void FMeshEntityComponentImpl::EndSimulation()
{
}

void FMeshEntityComponentImpl::UnregisterRenderProxyUpdate()
{
	FExecutionManager::Get().Unregister(RenderProxyUpdate);
	if (RenderProxyTransformUpdate.IsConnected())
	{
		FExecutionManager::Get().Unregister(RenderProxyTransformUpdate);
	}
	FExecutionManager::Get().Unregister(UpdateRenderProxySignal);
}

void FMeshEntityComponentImpl::SignalRenderProxyUpdate()
{
	if (IsAddedToWorld() && UpdateRenderProxySignal.IsConnected())
	{
		FExecutionManager::Get().Signal(UpdateRenderProxySignal);
	}
}

TNotNull<UWorld*> FMeshEntityComponentImpl::GetWorldChecked() const
{
	UWorld* WorldPtr = GetWorld();
	check(WorldPtr);
	return WorldPtr;
}

verse::entity* FMeshEntityComponentImpl::GetEntity() const
{
	verse::mesh_component* MeshComponent = GetMeshComponent();
	return MeshComponent ? MeshComponent->GetEntity() : nullptr;
}

UObject* FMeshEntityComponentImpl::GetUEAsset() const
{
	verse::mesh_component* MeshComponent = GetMeshComponent();
	return MeshComponent ? MeshComponent->GetUEAsset() : nullptr;
}

IInterface_AsyncCompilation* FMeshEntityComponentImpl::GetAsyncCompilationInterface() const
{
	verse::mesh_component* MeshComponent = GetMeshComponent();
	return MeshComponent ? Cast<IInterface_AsyncCompilation>(MeshComponent->GetUEAsset()) : nullptr;
}

FMatrix FMeshEntityComponentImpl::GetRenderMatrix() const
{
	return GetMeshComponentChecked()->GetRenderTransform().ToMatrixWithScale();
}

void FMeshEntityComponentImpl::OnRenderTransformOverrideChanged()
{
	bRenderTransformDirty = true;
	SignalRenderProxyUpdate();
}

void FMeshEntityComponentImpl::FlushCustomPrimitiveDataToScene()
{
	// Filled in place from the mesh component's own data, which outlives a transaction the write is deferred to: no temporary copy.
	PrimitiveSceneData.GetStateStreamHandle().OverwriteComponentData([&CustomPrimitiveData = GetMeshComponentChecked()->GetCustomPrimitiveData()](UE::StateStream::Primitive::FCustomDataComponent& ComponentData)
	{
		ComponentData.CustomPrimitiveData = CustomPrimitiveData;
	});
}

bool FMeshEntityComponentImpl::GetVisibleInGame() const
{
	verse::mesh_component* MeshComponent = GetMeshComponent();
	if (IsValid(MeshComponent) == false)
	{
		return false;
	}

	if (MeshComponent->GetHiddenInGame())
	{
		return false;
	}

	return MeshComponent->IsVisible();
}

bool FMeshEntityComponentImpl::GetVisibleInEditor() const
{
	verse::mesh_component* MeshComponent = GetMeshComponent();
	if (IsValid(MeshComponent) == false)
	{
		return false;
	}

#if WITH_EDITOR
	if (IsHiddenInEditor())
	{
		return false;
	}
#endif // WITH_EDITOR

	return MeshComponent->IsVisible();
}

void FMeshEntityComponentImpl::UpdateRenderProxy(float DeltaTime)
{
	if (bRenderStateDirty)
	{
		// Full renderstate recreation
		RecreateRenderState();
		check(!bRenderStateDirty);
		check(!bRenderTransformDirty);
	}
	// Push only while the proxy exists (UE::StateStream::Primitive::UpdatePrimitiveTransform adds proxy-less primitives from scratch);
	// a transform changed while the proxy is pending stays dirty and is applied when CreateRenderState rebuilds the scene desc.
	else if (IsRenderStateCreated())
	{
		// Piecewise renderstate updates
		if (bRenderTransformDirty)
		{
			const FTransform Transform = GetMeshComponentChecked()->GetRenderTransform();
			PrimitiveSceneDesc.Bounds = ComputeBounds(Transform);
			PrimitiveSceneDesc.LocalBounds = ComputeLocalBounds();
			PrimitiveSceneDesc.RenderMatrix = Transform.ToMatrixWithScale();
			PrimitiveSceneDesc.AttachmentRootPosition = Transform.GetLocation();

			// A render override follows a source pose (a socket, replicated movement), which doesn't blend: shown as written, and so is the
			// return to the logical transform once it is cleared
			const bool bPoseOverride = GetMeshComponentChecked()->HasRenderPoseOverride();
			if (FSceneInterface* Scene = GetWorldChecked()->Scene)
			{
				UE::StateStream::Primitive::UpdatePrimitiveTransform(*Scene, &PrimitiveSceneDesc, bPoseOverride || bPoseOverridden);
			}
			bPoseOverridden = bPoseOverride;
			bRenderTransformDirty = false;
		}
	}
}

FPrimitiveSceneProxyDesc& FMeshEntityComponentImpl::GetSceneProxyDesc()
{
	static FPrimitiveSceneProxyDesc Dummy;
	checkNoEntry();
	return Dummy;
}

const FPrimitiveSceneProxyDesc& FMeshEntityComponentImpl::GetSceneProxyDesc() const
{
	return const_cast<FMeshEntityComponentImpl*>(this)->GetSceneProxyDesc();
}

void FMeshEntityComponentImpl::ResetSceneProxyDescUnsupportedProperties()
{
	// Properties that will be initialized by InitializeSceneProxyDescDynamicProperties
	FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	SceneProxyDesc.ComponentId = FPrimitiveComponentId();
	SceneProxyDesc.StatId = TStatId();
	SceneProxyDesc.Owner = nullptr;
	SceneProxyDesc.World = nullptr;
	SceneProxyDesc.CustomPrimitiveData = nullptr;
	SceneProxyDesc.Scene = nullptr;
	SceneProxyDesc.PrimitiveComponentInterface = nullptr;
	SceneProxyDesc.FeatureLevel = ERHIFeatureLevel::Num;
	SceneProxyDesc.RuntimeVirtualTextures = TArrayView<URuntimeVirtualTexture*>();
	SceneProxyDesc.bIsVisible = false;
	SceneProxyDesc.bUsePSOPrecacheFallbackMaterial = false;
#if MESH_DRAW_COMMAND_STATS
	SceneProxyDesc.MeshDrawCommandStatsCategory = NAME_None;
#endif
}

void FMeshEntityComponentImpl::InitializeSceneProxyDescDynamicProperties()
{
	check(GetWorld());

#if WITH_EDITOR
	ResetSceneProxyDescUnsupportedProperties();
#endif

	FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	SceneProxyDesc.ComponentId = PrimitiveSceneData.PrimitiveSceneId;
	UObject const* AdditionalStatObjectPtr = GetUEAsset();
	SceneProxyDesc.StatId = AdditionalStatObjectPtr ? AdditionalStatObjectPtr->GetStatID(true) : TStatId();
	SceneProxyDesc.Owner = GetMeshComponent();
	SceneProxyDesc.World = GetWorld();
	SceneProxyDesc.CustomPrimitiveData = GetMeshComponentChecked()->GetCustomPrimitiveDataForWrite();
	SceneProxyDesc.Scene = GetScene();
#if WITH_EDITOR
	SceneProxyDesc.PrimitiveComponentInterface = this;
#endif
	SceneProxyDesc.FeatureLevel = SceneProxyDesc.Scene ? SceneProxyDesc.Scene->GetFeatureLevel() : ERHIFeatureLevel::Num;
	SceneProxyDesc.bUsePSOPrecacheFallbackMaterial = UsePSOPrecacheFallbackMaterial();
#if MESH_DRAW_COMMAND_STATS
	SceneProxyDesc.MeshDrawCommandStatsCategory = GetMeshDrawCommandStatsCategory();
#endif

#if WITH_EDITOR
	SceneProxyDesc.bShouldRenderSelected = bRenderAsSelected;
	SceneProxyDesc.bSelected = bRenderAsSelected;
	SceneProxyDesc.bIndividuallySelected = false;
	SceneProxyDesc.bIsHiddenEd = !GetVisibleInEditor();
	SceneProxyDesc.bIsVisibleEditor = GetVisibleInEditor();
	SceneProxyDesc.bLevelInstanceEditingState = bLevelInstanceEditingState;
	SceneProxyDesc.OverlayColor = OverlayColor;
	SceneProxyDesc.bWantsEditorEffects = OverlayColor.A != 0;
#endif

	SceneProxyDesc.bIsVisible = GetVisibleInGame();

	/////////////////////////////////////////////////////////////////////////////////
	// FN1 Internal Extensions BEGIN

	verse::mesh_component* MeshComponent = GetMeshComponent();
	SceneProxyDesc.TranslucencySortPriority = MeshComponent->GetTranslucencySortPriority();
	SceneProxyDesc.CastShadow = MeshComponent->GetCastShadow();
	SceneProxyDesc.bCastShadowAsTwoSided = MeshComponent->GetCastShadowAsTwoSided();
	SceneProxyDesc.bCastHiddenShadow = MeshComponent->GetCastHiddenShadow();
	SceneProxyDesc.bCastFarShadow = MeshComponent->GetCastFarShadow();
	SceneProxyDesc.bCastInsetShadow = MeshComponent->GetCastInsetShadow();
	SceneProxyDesc.bCastContactShadow = MeshComponent->GetCastContactShadow();
	SceneProxyDesc.bAffectDynamicIndirectLighting = MeshComponent->GetAffectDynamicIndirectLighting();
	SceneProxyDesc.bAffectIndirectLightingWhileHidden = MeshComponent->GetAffectIndirectLightingWhileHidden();
	SceneProxyDesc.bReceivesDecals = MeshComponent->GetReceivesDecals();
	SceneProxyDesc.bRenderCustomDepth = MeshComponent->GetRenderCustomDepth();
	SceneProxyDesc.CustomDepthStencilValue = MeshComponent->GetCustomDepthStencilValue();
	SceneProxyDesc.LightingChannels = MeshComponent->GetLightingChannels();
	SceneProxyDesc.bVisibleInReflections = MeshComponent->GetVisibleInReflections();
	SceneProxyDesc.bVisibleInRayTracing = MeshComponent->GetVisibleInRayTracing();
	SceneProxyDesc.CachedMaxDrawDistance = MeshComponent->GetMaxDrawDistance();

	if (MeshComponent->GetNeverDistanceCull())
	{
		SceneProxyDesc.CachedMaxDrawDistance = 0.0f;
	}

	// FN1 Internal Extensions END
	/////////////////////////////////////////////////////////////////////////////////
}

void FMeshEntityComponentImpl::OnVisualPropertyChanged()
{
	MarkRenderStateDirty();
}

#if MESH_DRAW_COMMAND_STATS
void FMeshEntityComponentImpl::SetMeshDrawCommandStatsCategory(FName InCategory)
{
	if (MeshDrawCommandStatsCategory != InCategory)
	{
		MeshDrawCommandStatsCategory = InCategory;
		MarkRenderStateDirty();
	}
}

FName FMeshEntityComponentImpl::GetMeshDrawCommandStatsCategory() const
{
	static const FName NAME_FMeshEntityComponentImpl("FMeshEntityComponentImpl");
	return MeshDrawCommandStatsCategory.IsNone() ? NAME_FMeshEntityComponentImpl : MeshDrawCommandStatsCategory;
}
#endif // MESH_DRAW_COMMAND_STATS

void FMeshEntityComponentImpl::BuildSceneDesc()
{
	FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	PrimitiveSceneDesc.ProxyDesc = &SceneProxyDesc;
	PrimitiveSceneDesc.PrimitiveComponentInterface = this;
	PrimitiveSceneDesc.PrimitiveSceneData = &PrimitiveSceneData;
	PrimitiveSceneDesc.SceneProxy = nullptr;
	PrimitiveSceneDesc.PrimitiveUObject = GetMeshComponent();
	// The render transform, so a rebuilt proxy keeps the render override and offset like a piecewise transform update does.
	const FTransform Transform = GetMeshComponentChecked()->GetRenderTransform();
	PrimitiveSceneDesc.RenderMatrix = Transform.ToMatrixWithScale();
	PrimitiveSceneDesc.AttachmentRootPosition = Transform.GetTranslation();
	PrimitiveSceneDesc.Bounds = ComputeBounds(Transform);
	PrimitiveSceneDesc.LocalBounds = ComputeLocalBounds();
	PrimitiveSceneDesc.Mobility = SceneProxyDesc.Mobility;
}

void FMeshEntityComponentImpl::RecreateRenderState()
{
	if (ProxyState == ProxyCreationState::Creating)
	{
		return;
	}

	// The end-of-frame update does not allow a dirty state, so a request that cannot build a proxy is dropped. If the
	// asset is still compiling, PostStaticMeshCompilation or PostAssetCompilation rebuilds the render state once it is done.
	if (GetAsyncCompilationInterface() && GetAsyncCompilationInterface()->IsCompiling())
	{
		bRenderStateDirty = false;
		bRenderTransformDirty = false;
		return;
	}

	DestroyRenderState();

	if (ProxyState == ProxyCreationState::Pending)
	{
		if (ShouldCreateRenderState())
		{
			CreateRenderState(nullptr);
		}
		else
		{
			bRenderStateDirty = false;
			bRenderTransformDirty = false;
		}
	}
}

void FMeshEntityComponentImpl::UpdateRenderProxyTransform(float DeltaTime)
{
	// The transform-changed connector is live even while the impl is not added to the world (e.g. asset-less); mirrors the gate in SignalRenderProxyUpdate.
	if (!IsAddedToWorld())
	{
		return;
	}

	bRenderTransformDirty = true;
	UpdateRenderProxy(DeltaTime);
}

#if WITH_EDITOR

void FMeshEntityComponentImpl::SetOverlayColor(FColor InOverlayColor)
{
	if (OverlayColor != InOverlayColor)
	{
		OverlayColor = InOverlayColor;

		MarkRenderStateDirty();
	}
}

void FMeshEntityComponentImpl::SetRenderAsSelected(bool bInSelected)
{
	if (bRenderAsSelected != bInSelected)
	{
		bRenderAsSelected = bInSelected;

		if (PrimitiveSceneData.SceneProxy)
		{
			PrimitiveSceneData.SceneProxy->SetSelection_GameThread(bRenderAsSelected);
		}
	}
}

void FMeshEntityComponentImpl::SetLevelInstanceEditingState(bool bInLevelInstanceEditingState)
{
	if (bLevelInstanceEditingState != bInLevelInstanceEditingState)
	{
		bLevelInstanceEditingState = bInLevelInstanceEditingState;

		if (PrimitiveSceneData.SceneProxy)
		{
			PrimitiveSceneData.SceneProxy->SetLevelInstanceEditingState_GameThread(bInLevelInstanceEditingState);
		}
	}
}

void FMeshEntityComponentImpl::SetHiddenInEditor(bool bHidden)
{
	// The actual state is already set on the TEDS row for the component so we just have to mark the render state as dirty here
	// This function should only be called by a TEDS processor when the state actually changes so we don't need to check
	MarkRenderStateDirty();
}

bool FMeshEntityComponentImpl::IsHiddenInEditor() const
{
	using namespace UE::Editor::DataStorage;
	
	// The visibility is stored on the component row in TEDS, so grab it from there directly
	const ICoreProvider* Storage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
	const ICompatibilityProvider* StorageCompat = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (Storage && StorageCompat)
	{
		RowHandle ComponentRow = StorageCompat->FindRowWithCompatibleObjectExplicit(GetMeshComponent());
		
		if (const FVisibleInEditorColumn* VisibilityColumn = Storage->GetColumn<FVisibleInEditorColumn>(ComponentRow))
		{
			return !VisibilityColumn->bIsVisibleInEditor;
		}
	}
	return false; // default to always visible
}

#endif // WITH_EDITOR

FBoxSphereBounds FMeshEntityComponentImpl::GetLocalBounds() const
{
	// The description keeps the bounds of the last build while a mesh compile has the render state out of the scene (Pending).
	check(ProxyState != ProxyCreationState::None);
	return PrimitiveSceneDesc.LocalBounds;
}

bool FMeshEntityComponentImpl::IsFirstPersonRelevant() const
{
	return GetSceneProxyDesc().IsFirstPersonRelevant();
}

#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
void FMeshEntityComponentImpl::OnPrecacheFinished(int32 JobSetThatJustCompleted)
{
	check(bGEnableMeshComponentPSOSupport);

	QUICK_SCOPE_CYCLE_COUNTER(STAT_PSOPrecacheFinishedTask);
	int32 CurrJobSetCompleted = LatestPSOPrecacheJobSetCompleted.load();
	while (CurrJobSetCompleted < JobSetThatJustCompleted && !LatestPSOPrecacheJobSetCompleted.compare_exchange_weak(CurrJobSetCompleted, JobSetThatJustCompleted)) {}
	MarkRenderStateDirty();
}

void FMeshEntityComponentImpl::RequestRecreateRenderStateWhenPSOPrecacheFinished(const FGraphEventArray& PSOPrecacheCompileEvents)
{
	check(bGEnableMeshComponentPSOSupport);

	struct FPSOPrecacheFinishedTask
	{
		explicit FPSOPrecacheFinishedTask(FMeshEntityComponentImpl* InImpl, int32 InJobSetThatJustCompleted)
			: WeakOwner(InImpl->GetMeshComponent())
			, Impl(InImpl)
			, JobSetThatJustCompleted(InJobSetThatJustCompleted)
		{
		}

		static TStatId GetStatId() { return TStatId(); }
		static ENamedThreads::Type GetDesiredThread() { return ENamedThreads::GameThread; }
		static ESubsequentsMode::Type GetSubsequentsMode() { return ESubsequentsMode::TrackSubsequents; }

		void DoTask(ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent)
		{
			if (WeakOwner.IsValid())
			{
				// Validate that the component is still part of a streamed-in level
				if (Impl->GetWorld())
				{
					Impl->OnPrecacheFinished(JobSetThatJustCompleted);
				}
			}
		}

		TWeakObjectPtr<verse::mesh_component> WeakOwner;
		FMeshEntityComponentImpl* Impl;
		int32 JobSetThatJustCompleted;
	};

	// If the proxy creation strategy relies on knowing when the precached PSO has been compiled,
	// schedule a task to mark the render state dirty when all PSOs are compiled so the proxy gets recreated.
	if (GetPSOPrecacheProxyCreationStrategy() != EPSOPrecacheProxyCreationStrategy::AlwaysCreate)
	{
		LatestPSOPrecacheJobSet++;
		// Even if PSOPrecacheCompileEvents is empty, still push the completion task as it needs to run on the Game Thread and call MarkRenderStateDirty
		TGraphTask<FPSOPrecacheFinishedTask>::CreateTask(&PSOPrecacheCompileEvents).ConstructAndDispatchWhenReady(this, LatestPSOPrecacheJobSet);
	}
	bPSOPrecacheCalled = true;
}

void FMeshEntityComponentImpl::SetupPrecachePSOParams(FPSOPrecacheParams& Params)
{
	check(bGEnableMeshComponentPSOSupport);

	const FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();

	// Default fields
	Params.bRenderInMainPass = SceneProxyDesc.bRenderInMainPass;
	Params.bRenderInDepthPass = SceneProxyDesc.bRenderInDepthPass;
	Params.bRenderCustomDepth = SceneProxyDesc.bRenderInDepthPass;
	Params.bUsesIndirectLightingCache = SceneProxyDesc.bHasStaticLighting && SceneProxyDesc.IndirectLightingCacheQuality != ILCQ_Off;
	Params.bStaticLighting = SceneProxyDesc.bHasStaticLighting;
	Params.SetStencilWriteMask(FRendererStencilMaskEvaluation::ToStencilMask(SceneProxyDesc.CustomDepthStencilWriteMask));
	Params.SetMovable(IsMovableForPSOPrecache(SceneProxyDesc.Mobility));

	// Dynamic fields
	verse::mesh_component* MeshComponent = GetMeshComponent();

	Params.bCastShadowAsTwoSided = MeshComponent->GetCastShadowAsTwoSided();
	Params.bCastShadow = MeshComponent->GetCastShadow();
	Params.bAffectDynamicIndirectLighting = MeshComponent->GetAffectDynamicIndirectLighting();

	TArray<UMaterialInterface*> UsedMaterials;
	GetUsedMaterials(UsedMaterials);

	for (const UMaterialInterface* MaterialInterface : UsedMaterials)
	{
		if (MaterialInterface && MaterialInterface->IsUsingWorldPositionOffset_Concurrent(GMaxRHIShaderPlatform))
		{
			Params.bAnyMaterialHasWorldPositionOffset = true;
			break;
		}
	}
}

#endif

bool FMeshEntityComponentImpl::IsPSOPrecaching() const
{
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	// Reached from proxy creation inside a closed Verse transaction, and the job-set counters are atomics closed code cannot touch.
	// The precache state is not transactional, so read it in the open.
	return AutoRTFM::Open([this]() -> bool
	{
		return bGEnableMeshComponentPSOSupport && (LatestPSOPrecacheJobSetCompleted != LatestPSOPrecacheJobSet);
	});
#else
	return false;
#endif
}

bool FMeshEntityComponentImpl::UsePSOPrecacheFallbackMaterial() const
{
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	return bGEnableMeshComponentPSOSupport && IsPSOPrecaching() && GetPSOPrecacheProxyCreationStrategy() == EPSOPrecacheProxyCreationStrategy::UseFallbackMaterialUntilPSOPrecached;
#else
	return false;
#endif
}

bool FMeshEntityComponentImpl::CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority NewPSOPrecachePriority)
{
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	// Reached from the engine CreateSceneProxy templates inside a closed Verse transaction.
	// The atomic counters and priority are AutoRTFM hazards there, and a priority boost is a non-transactional side effect anyway, so run in the open.
	return AutoRTFM::Open([this, NewPSOPrecachePriority]() -> bool
	{
		check(bGEnableMeshComponentPSOSupport);

		// Compares the counters directly rather than through IsPSOPrecaching, whose own open region is redundant inside this one.
		const bool bPrecacheStillRunning = bGEnableMeshComponentPSOSupport && (LatestPSOPrecacheJobSetCompleted != LatestPSOPrecacheJobSet);

		ensure(!IsComponentPSOPrecachingEnabled() || bPSOPrecacheCalled);
		check(NewPSOPrecachePriority == EPSOPrecachePriority::High || NewPSOPrecachePriority == EPSOPrecachePriority::Highest);

		if (bPrecacheStillRunning && PSOPrecacheRequestPriority < NewPSOPrecachePriority)
		{
			// Only boost PSO priority if PSO task was started
			if (LatestPSOPrecacheJobSetCompleted != LatestPSOPrecacheJobSet)
			{
				BoostPSOPriority(NewPSOPrecachePriority, MaterialPSOPrecacheRequestIDs);
			}
			PSOPrecacheRequestPriority = NewPSOPrecachePriority;
		}
		return bPrecacheStillRunning;
	});
#else
	return false;
#endif
}

bool FMeshEntityComponentImpl::IsRenderStateCreated() const 
{
	return ProxyState == ProxyCreationState::Created;
}

bool FMeshEntityComponentImpl::IsRenderStateDirty() const 
{
	return bRenderStateDirty;
}

bool FMeshEntityComponentImpl::IsRegistered() const 
{
	//@ec-todo: Should be synced with AddedToWorld, but not available yet as an API
	return (ProxyState != ProxyCreationState::None);
}

bool FMeshEntityComponentImpl::IsUnreachable() const
{
	const verse::mesh_component* MeshComponent = GetMeshComponent();
	return !MeshComponent || MeshComponent->IsUnreachable();
}

bool FMeshEntityComponentImpl::IsStaticMobility() const
{
	return false;
}

bool FMeshEntityComponentImpl::IsMipStreamingForced() const
{
	return false;
}

UWorld* FMeshEntityComponentImpl::GetWorld() const
{
	const verse::mesh_component* MeshComponent = GetMeshComponent();
	return MeshComponent ? MeshComponent->GetWorld() : nullptr;
}

FSceneInterface* FMeshEntityComponentImpl::GetScene() const 
{
	if (UWorld* World = GetWorld())
	{
		return World->Scene;
	}
	return nullptr;
}

FPrimitiveComponentId FMeshEntityComponentImpl::GetPrimitiveSceneId() const
{
	return PrimitiveSceneData.PrimitiveSceneId;
}

FPrimitiveSceneProxy* FMeshEntityComponentImpl::GetSceneProxy() const 
{
	return PrimitiveSceneData.SceneProxy;
}

void FMeshEntityComponentImpl::GetPrimitiveStats(FPrimitiveStats& PrimitiveStats) const
{
	//@todo-ec: implement
}

UObject* FMeshEntityComponentImpl::GetUObject()
{
	return GetMeshComponent();
}

const UObject* FMeshEntityComponentImpl::GetUObject() const
{
	return GetMeshComponent();
}

void FMeshEntityComponentImpl::MarkRenderStateDirty() 
{
	bRenderStateDirty = true;
	SignalRenderProxyUpdate();
}

void FMeshEntityComponentImpl::OnRenderAssetFirstLodChange(const UStreamableRenderAsset* RenderAsset, int32 FirstLodIndex)
{
	// Implementation not required.
}

void FMeshEntityComponentImpl::DestroyRenderState()
{
	if (ProxyState == ProxyCreationState::Created)
	{
		if (FSceneInterface* Scene = GetWorldChecked()->Scene)
		{
			// From closed (AutoRTFM) code the entity's proxy component is written at commit, ahead of this release (Private::SetPrimitiveProxy):
			// an entity created and released in one transaction still brings the renderer the proxy it deletes.
			UE::StateStream::Primitive::ReleaseSceneProxy(&PrimitiveSceneDesc);
		}

		bRenderStateDirty = false;
		bRenderTransformDirty = false;

#if WITH_EDITOR
		FObjectCacheEventSink::NotifyRenderStateChanged_Concurrent(this);
#endif

		ProxyState = ProxyCreationState::Pending;
	}
}

void FMeshEntityComponentImpl::CreateRenderState(FRegisterComponentContext* Context) 
{
	//@todo-ec: Batch registration support
	/*if (Context)
	{
	}*/
	check(ProxyState == ProxyCreationState::Pending);
	check(!PrimitiveSceneData.SceneProxy);

	bRenderStateDirty = false;
	bRenderTransformDirty = false;

#if WITH_EDITOR
	FObjectCacheEventSink::NotifyRenderStateChanged_Concurrent(this);
#endif

	BuildSceneDesc();
	// Created with a render pose override (BuildSceneDesc uses GetRenderTransform): the return to the logical transform once it is cleared
	// snaps, as from a later update
	bPoseOverridden = GetMeshComponentChecked()->HasRenderPoseOverride();

	if (FSceneInterface* Scene = GetScene())
	{
		// Its source type is the mesh component's class (PrimitiveUObject).
		UE::StateStream::Primitive::CreateSceneProxy(Scene->GetWorld(), &PrimitiveSceneDesc);
	}

	ProxyState = ProxyCreationState::Created;

	ConditionalNotifyStreamingPrimitiveUpdated_Concurrent();
}

FString FMeshEntityComponentImpl::GetName() const
{
	const verse::mesh_component* MeshComponent = GetMeshComponent();
	return MeshComponent ? MeshComponent->GetName() : FString();
}

FString FMeshEntityComponentImpl::GetFullName() const
{
	const verse::mesh_component* MeshComponent = GetMeshComponent();
	return MeshComponent ? MeshComponent->GetFullName() : FString();
}

void FMeshEntityComponentImpl::PrecachePSOs()
{
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	if (bGEnableMeshComponentPSOSupport)
	{
		// Reached from mesh_component initialization inside a closed Verse transaction.
		// The atomic writes and async compile kicks below are AutoRTFM hazards there and cannot roll back on abort.
		// Defer to commit: outside a transaction this runs immediately, inside one only if the initialization commits.
		AutoRTFM::OnCommit([this]
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(FMeshEntityComponentImpl::PrecachePSOs);

			// Clear the current request data
			MaterialPSOPrecacheRequestIDs.Empty();
			PSOPrecacheRequestPriority = EPSOPrecachePriority::Medium;

			// Collect the data from the derived classes
			FPSOPrecacheParams PSOPrecacheParams;
			SetupPrecachePSOParams(PSOPrecacheParams);

			FMaterialInterfacePSOPrecacheParamsList PSOPrecacheDataArray;
			CollectPSOPrecacheData(PSOPrecacheParams, PSOPrecacheDataArray);

			// Set priority
			for (FMaterialInterfacePSOPrecacheParams& Params : PSOPrecacheDataArray)
			{
				Params.Priority = PSOPrecacheRequestPriority;
			}

			FGraphEventArray GraphEvents;
			PrecacheMaterialPSOs(PSOPrecacheDataArray, MaterialPSOPrecacheRequestIDs, GraphEvents);

			RequestRecreateRenderStateWhenPSOPrecacheFinished(GraphEvents);
		});
	}
#endif
}

FTransform FMeshEntityComponentImpl::GetTransform() const 
{
	verse::mesh_component* MeshComponent = GetMeshComponent();
	check(MeshComponent);

	return MeshComponent->GetTransform();
}

const FBoxSphereBounds& FMeshEntityComponentImpl::GetBounds() const
{
	// validate we don't call this while it's not initialized
	check(ProxyState != ProxyCreationState::None);
	return PrimitiveSceneDesc.Bounds;
}

float FMeshEntityComponentImpl::GetLastRenderTimeOnScreen() const 
{
	return PrimitiveSceneData.GetLastRenderTimeOnScreen();
}

UObject* FMeshEntityComponentImpl::GetOwner() const 
{
	return GetEntity();
}

FRenderAssetOwnerStreamingState& FMeshEntityComponentImpl::GetStreamingState() const
{
	return StreamingState;
}

ULevel* FMeshEntityComponentImpl::GetComponentLevel() const
{
	verse::entity* VerseEntity = GetEntity();
	return VerseEntity ? VerseEntity->GetLevel() : nullptr;
}

IPrimitiveComponent* FMeshEntityComponentImpl::GetLODParentPrimitive() const
{
	// No nested primitives
	return nullptr;
}

float FMeshEntityComponentImpl::GetMinDrawDistance() const
{
	return GetSceneProxyDesc().MinDrawDistance;
}

float FMeshEntityComponentImpl::GetStreamingScale() const
{
	return 1.0f;
}

UStreamableRenderAsset* FMeshEntityComponentImpl::GetStreamableNaniteAsset() const
{
	return nullptr;
}

void FMeshEntityComponentImpl::GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const
{
}

FString FMeshEntityComponentImpl::GetOwnerName() const 
{
	verse::entity* Entity = GetEntity();
	return Entity ? Entity->GetName() : FString();
}

#if WITH_EDITOR
HHitProxy* FMeshEntityComponentImpl::CreateMeshHitProxy(int32 SectionIndex, int32 MaterialIndex) 
{
	return new HEntityComponentHitProxy(GetMeshComponent(), SectionIndex, MaterialIndex);
}
#endif

HHitProxy* FMeshEntityComponentImpl::CreatePrimitiveHitProxies(TArray<TRefCountPtr<HHitProxy> >& OutHitProxies) 
{
	HHitProxy* MeshHitProxy = new HEntityComponentHitProxy(GetMeshComponent());
	OutHitProxies.Add(MeshHitProxy);
	return MeshHitProxy;
}

void FMeshEntityComponentImpl::ConditionalNotifyStreamingPrimitiveUpdated_Concurrent() const
{
	if (!StreamingState.IsIgnoreStreamingManagerUpdate())
	{
		if (FStreamingManagerCollection* Collection = IStreamingManager::Get_Concurrent())
		{
			Collection->NotifyPrimitiveUpdated_Concurrent(this);
		}
	}
}
