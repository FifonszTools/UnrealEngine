// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mesh/MassPrimitiveRenderStateHelper.h"

#include "Async/TaskGraphInterfaces.h"
#include "ContentStreaming.h"
#include "Elements/Framework/TypedElementHandle.h"
#include "Engine/World.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "MassCreateRenderStateContext.h"
#include "MassDestroyRenderStateContext.h"
#include "MassSignalSubsystem.h"
#include "MassUpdateRenderStateContext.h"
#include "Materials/MaterialRenderProxyDependencies.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassEngineMeshRenderPoseUtils.h"
#include "PrimitiveComponentHelper.h"
#include "PrimitiveSceneDesc.h"
#include "PrimitiveSceneProxyDesc.h"
#include "SceneInterface.h"
#include "StateStream/StateStreamPrimitiveUtils.h"
#include "UnrealEngine.h"


#if WITH_EDITOR
#include "ObjectCacheEventSink.h"
#endif //WITH_EDITOR

//----------------------------------------------------------------------//
// FMassPrimitiveRenderStateHelper
//----------------------------------------------------------------------//
FMassPrimitiveRenderStateHelper::FMassPrimitiveRenderStateHelper(const FMassEntityHandle InEntityHandle, const TNotNull<FMassEntityManager*> InEntityManager, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment)
	: Super(InEntityHandle, InEntityManager)
{
	// Copying data from fragment as scene proxy descriptors take a view on this array
	CustomPrimitiveData = RenderPrimitiveFragment.CustomPrimitiveData;
}

FMassPrimitiveRenderStateHelper::~FMassPrimitiveRenderStateHelper()
{
	// FMassRenderStateFragmentBase::ReleaseRenderStateHelper detaches the helper through OnReleased.
	ensureMsgf(!StreamingState.IsAttachedToStreamingManager(), TEXT("Mass render state helper destroyed while still attached to the render asset streamer."));
}

const FMassRenderPrimitiveFragment& FMassPrimitiveRenderStateHelper::GetRenderPrimitiveFragment() const
{
	return GetEntityManager().GetFragmentDataChecked<FMassRenderPrimitiveFragment>(EntityHandle);
}

FMassRenderPrimitiveFragment& FMassPrimitiveRenderStateHelper::GetMutableRenderPrimitiveFragment()
{
	return GetEntityManager().GetFragmentDataChecked<FMassRenderPrimitiveFragment>(EntityHandle);
}

void FMassPrimitiveRenderStateHelper::ResetSceneProxyDescUnsupportedProperties()
{
	// Unsupported properties
	FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	//SceneProxyDesc.bLevelInstanceEditingState = false; //@Todo FastGeo will need to turn this off outside of this method
	//SceneProxyDesc.bSelectable = false; //@Todo FastGeo will need to turn this off outside of this method
	SceneProxyDesc.bUseEditorCompositing = false;
	SceneProxyDesc.bIsBeingMovedByEditor = false;
	//SceneProxyDesc.bSelected = false; //@Todo FastGeo will need to turn this off outside of this method
	//SceneProxyDesc.bIndividuallySelected = false; //@Todo FastGeo will need to turn this off outside of this method
	//SceneProxyDesc.bShouldRenderSelected = false; //@Todo FastGeo will need to turn this off outside of this method
	SceneProxyDesc.bWantsEditorEffects = false;
	SceneProxyDesc.bIsHiddenEd = false;
	SceneProxyDesc.bIsOwnerEditorOnly = false;
#if WITH_EDITOR
	SceneProxyDesc.bIsOwnedByFoliage = false;
#endif // WITH_EDITOR
	SceneProxyDesc.HiddenEditorViews = 0;
#if WITH_EDITOR
	SceneProxyDesc.OverlayColor = FColor(EForceInit::ForceInitToZero);
#endif // WITH_EDITOR
	SceneProxyDesc.Component = nullptr;

	// Properties that will be initialized by InitializeSceneProxyDescDynamicProperties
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
#endif // MESH_DRAW_COMMAND_STATS
}

bool FMassPrimitiveRenderStateHelper::IsDrawnInGame() const
{
	// Drawn in game must consider both the component bIsVisible flag AND the bIsHidden flag (which actually originates from the actor bHiddenInGame property)
	// This logic mimics what is done to initialize FPrimitiveSceneProxy::DrawInGame
	return GetSceneProxyDesc().bIsVisible && !GetSceneProxyDesc().bIsHidden;
}

EComponentMobility::Type FMassPrimitiveRenderStateHelper::GetMobility() const
{
	return GetSceneProxyDesc().Mobility;
}

void FMassPrimitiveRenderStateHelper::UpdateVisibility()
{
	const FMassRenderPrimitiveFragment& RenderPrimitiveFragment = GetRenderPrimitiveFragment();

	// Update SceneProxyDesc.bIsVisible as it's dependant on component and component cluster visibility
	FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	SceneProxyDesc.bIsVisible = RenderPrimitiveFragment.bIsVisible;
#if WITH_EDITOR
	// Editor views (Simulate) consult DrawInEditor: it must reflect game visibility (or a hidden proxy stays visible in Simulate-in-editor)
	// AND the publisher's hidden-in-editor state.
	// Re-derive both terms every update - accumulating onto the previous value would latch false permanently once the entity is game-hidden.
	SceneProxyDesc.bIsVisibleEditor = !IsHiddenInEditor() && SceneProxyDesc.bIsVisible;
#endif // WITH_EDITOR
}

#if WITH_EDITOR
bool FMassPrimitiveRenderStateHelper::IsHiddenInEditor() const
{
	const FMassEditorVisualizationFragment* EditorMeshFragment = GetEntityManager().GetConstSharedFragmentDataPtr<FMassEditorVisualizationFragment>(EntityHandle);
	return EditorMeshFragment && EditorMeshFragment->bHiddenInEditor;
}
#endif // WITH_EDITOR

FMassRenderPrimitiveFragment& FMassPrimitiveRenderStateHelper::GetMutableRenderPrimitiveFragment(const FMassEntityView& EntityView)
{
	return EntityView.GetFragmentData<FMassRenderPrimitiveFragment>();
}

void FMassPrimitiveRenderStateHelper::UpdateTransform(const FMassPrimitiveRenderPose& RenderPose, const FMassRenderPrimitiveFragment& RenderPrimitiveFragment)
{
	if (!IsRenderStateCreated())
	{
		// Destroyed-but-not-recreated window: UE::StateStream::Primitive::UpdatePrimitiveTransform treats a null proxy as "add from scratch"
		// and would create a proxy behind Mass's back (ProxyState still None), double-adding once the create pass runs.
		// The recreate republishes the transform, so dropping the update here is lossless.
		return;
	}

	FSceneInterface* Scene = GetScene();
	checkf(Scene, TEXT("Expecting a scene if this method is called"));

	SceneDesc.RenderMatrix = RenderPose.Transform.ToMatrixWithScale();
	SceneDesc.AttachmentRootPosition = RenderPose.Transform.GetTranslation();
	// Published as they stand: a kind whose bounds depend on the transform refreshes them in RefreshFromFragments, which runs first.
	SceneDesc.LocalBounds = RenderPrimitiveFragment.LocalBounds;
	SceneDesc.Bounds = RenderPrimitiveFragment.WorldBounds;

	// A render-only pose follows a source pose (a socket, replicated movement), which doesn't blend: shown as written, and so is the return
	// to the simulated transform once it is cleared
	UE::StateStream::Primitive::UpdatePrimitiveTransform(*Scene, &SceneDesc, RenderPose.bRenderOnly || bPoseOverridden);
	bPoseOverridden = RenderPose.bRenderOnly;
}

#if WITH_EDITOR
void FMassPrimitiveRenderStateHelper::UpdateSelection()
{
	const FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	if (PrimitiveSceneData.SceneProxy)
	{
		PrimitiveSceneData.SceneProxy->SetSelection_GameThread(SceneProxyDesc.ShouldRenderSelected());
	}
}

void FMassPrimitiveRenderStateHelper::UpdateLevelInstanceEditingState()
{
	const FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	if (PrimitiveSceneData.SceneProxy)
	{
		PrimitiveSceneData.SceneProxy->SetLevelInstanceEditingState_GameThread(SceneProxyDesc.GetLevelInstanceEditingState());
	}
}
#endif// WITH_EDITOR

void FMassPrimitiveRenderStateHelper::InitializeSceneProxyDescDynamicProperties()
{
	check(GetWorld());
	check(GetScene());

	ResetSceneProxyDescUnsupportedProperties();

	// Initialize non-serialized properties
	FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	SceneProxyDesc.ComponentId = GetPrimitiveSceneId();
	UObject const* AdditionalStatObjectPtr = AdditionalStatObject();
	SceneProxyDesc.StatId = AdditionalStatObjectPtr ? AdditionalStatObjectPtr->GetStatID(true) : TStatId();
	SceneProxyDesc.Owner = GetOwner();
	SceneProxyDesc.World = GetWorld();

	// Refresh from the fragment so a recreation picks up runtime custom-data changes, not the construction-time snapshot.
	const FMassRenderPrimitiveFragment& RenderPrimitiveFragment = GetRenderPrimitiveFragment();
	CustomPrimitiveData = RenderPrimitiveFragment.CustomPrimitiveData;

	SceneProxyDesc.CustomPrimitiveData = &CustomPrimitiveData;
	SceneProxyDesc.Scene = GetScene();
	SceneProxyDesc.PrimitiveComponentInterface = this;
	SceneProxyDesc.FeatureLevel = SceneProxyDesc.Scene->GetFeatureLevel();
	ResolvedRuntimeVirtualTextures.Reset(RenderPrimitiveFragment.RuntimeVirtualTextures.Num());
	for (const TWeakObjectPtr<URuntimeVirtualTexture>& RuntimeVirtualTexture : RenderPrimitiveFragment.RuntimeVirtualTextures)
	{
		URuntimeVirtualTexture* ResolvedRuntimeVirtualTexture = RuntimeVirtualTexture.Get();
		// An unset slot stays, as in UPrimitiveComponent::RuntimeVirtualTextures, while the slot of a collected texture is dropped.
		if (ResolvedRuntimeVirtualTexture != nullptr || RuntimeVirtualTexture.IsExplicitlyNull())
		{
			ResolvedRuntimeVirtualTextures.Add(ResolvedRuntimeVirtualTexture);
		}
	}
	SceneProxyDesc.RuntimeVirtualTextures = ResolvedRuntimeVirtualTextures;
	SceneProxyDesc.bUsePSOPrecacheFallbackMaterial = UsePSOPrecacheFallbackMaterial();
#if MESH_DRAW_COMMAND_STATS
	SceneProxyDesc.MeshDrawCommandStatsCategory = GetMeshDrawCommandStatsCategory();
#endif // MESH_DRAW_COMMAND_STATS
	//check(SceneProxyDesc.bIsInstancedStaticMesh == (this->IsA<FFastGeoInstancedStaticMeshComponent>() || this->IsA<FFastGeoProceduralISMComponent>()));
	UpdateVisibility();
}

FPrimitiveSceneDesc FMassPrimitiveRenderStateHelper::BuildSceneDesc()
{
	const FMassRenderPrimitiveFragment& RenderPrimitiveFragment = GetRenderPrimitiveFragment();

	// Built before the proxy on creation (entity first): UE::StateStream::Primitive::CreateSceneProxy sets the proxy it builds.
	FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	SceneDesc.SceneProxy = GetSceneProxy();
	SceneDesc.ProxyDesc = &SceneProxyDesc;
	SceneDesc.PrimitiveSceneData = &PrimitiveSceneData;
#if WITH_EDITOR
	SceneDesc.PrimitiveComponentInterface = this;
#endif
	SceneDesc.RenderMatrix = GetRenderMatrix();
	SceneDesc.AttachmentRootPosition = GetTransform().GetTranslation();
	SceneDesc.LocalBounds = RenderPrimitiveFragment.LocalBounds;
	SceneDesc.Bounds = GetFragmentWorldBounds();
	SceneDesc.Mobility = SceneProxyDesc.Mobility;
	SceneDesc.SourceTypeId = GetEntitySourceTypeId();

	return SceneDesc;
}

int32 FMassPrimitiveRenderStateHelper::GetEntitySourceTypeId() const
{
	return UE::StateStream::GetSourceTypeId<FMassPrimitiveRenderStateHelper>();
}

void FMassPrimitiveRenderStateHelper::CreateRenderState(FRegisterComponentContext* Context)
{
	//FWriteScopeLock WriteLock(*Lock.Get());
	check(ProxyState == EProxyCreationState::None);
	ProxyState = EProxyCreationState::Creating;
	bRenderStateDirty = false;

#if WITH_EDITOR
	NotifyRenderStateChanged();
#endif

	FSceneInterface* Scene = GetScene();
	check(Scene);

	// Entity first: the primitive's entity is created before the proxy is built, then the scene adds the primitive with it.
	EMassSceneProxyCreationError Error = EMassSceneProxyCreationError::None;
	FPrimitiveSceneDesc Desc = BuildSceneDesc();
	// Created with a render-only pose: the return to the simulated transform once it is cleared snaps, as from a later update
	bPoseOverridden = UE::MassEngine::Mesh::HasRenderOnlyPose(FMassEntityView(GetEntityManager(), GetEntityHandle()));
	FPrimitiveSceneProxy* SceneProxy = UE::StateStream::Primitive::CreateSceneProxy(Scene->GetWorld(), &Desc, [this, &Error](FPrimitiveSceneDesc*)
	{
		// No UPrimitiveComponent to dirty later, so a proxy-less material instance materializes instead of going untracked.
		UE::MaterialInstance::FScopedRenderProxyDependent DependencyScope(UE::MaterialInstance::ForceMaterializeRenderProxies);
		FPrimitiveSceneProxy* BuiltProxy = CreateSceneProxy(&Error);
		check(!BuiltProxy || GetSceneProxy() == BuiltProxy);
		return BuiltProxy;
	});
	if (SceneProxy)
	{
		ProxyState = EProxyCreationState::Created;

		NotifyStreamingPrimitiveUpdated();
	}
	else if (Error == EMassSceneProxyCreationError::WaitingPSOs)
	{
		ProxyState = EProxyCreationState::Delayed;
	}
	else
	{
		ProxyState = EProxyCreationState::None;
	}
}

FString FMassPrimitiveRenderStateHelper::GetName() const
{
	return GetNameSafe(GetEntityManager().GetOwner());
}

FString FMassPrimitiveRenderStateHelper::GetFullName() const
{
	return GetFullNameSafe(GetEntityManager().GetOwner());
}

void FMassPrimitiveRenderStateHelper::OnReleased()
{
	DetachFromStreamingManager();
}

void FMassPrimitiveRenderStateHelper::ReleaseRenderState(FMassDestroyRenderStateContext* Context)
{
	//FWriteScopeLock WriteLock(*Lock.Get());
	// A caller reaching a gated-out primitive clears the created tag, releases the helper, or destroys the entity, whose destroy pass releases it.
	// A cleared tag lets the next create pass run the gate again.
	// A released helper must not keep the gated-out state, which would let a late PSO callback reach its dead entity.
	// The other callers never reach one: the resets of a delayed creation, which is never gated out, and the engine sweep's bare destroy.
	bCreateGatedOut = false;

	if (GetSceneProxy())
	{
		FSceneInterface* Scene = GetScene();
		check(Scene);

		check(ProxyState == EProxyCreationState::Created);

		// Takes the proxy and its entity out of the scene data: the scene releases the entity as it destroys the proxy's resources, with the
		// destroy context's batch. The renderer removes the primitive when it consumes the release.
		FMassDestroyRenderStateContext::DestroyProxy(Context, PrimitiveSceneData, Scene);
		PrimitiveSceneData.ReleaseHitProxies();

		ProxyState = EProxyCreationState::None;

		bRenderStateDirty = false;

#if WITH_EDITOR
		NotifyRenderStateChanged();
#endif
	}
	else
	{
		check(ProxyState == EProxyCreationState::None || ProxyState == EProxyCreationState::Delayed);
		ProxyState = EProxyCreationState::None;
	}
}

#if WITH_EDITOR
void FMassPrimitiveRenderStateHelper::NotifyRenderStateChanged()
{
	FObjectCacheEventSink::NotifyRenderStateChanged_Concurrent(this);
}
#endif

bool FMassPrimitiveRenderStateHelper::IsRenderStateDirty() const
{
	return bRenderStateDirty;
}

bool FMassPrimitiveRenderStateHelper::IsRenderStateCreated() const
{
	return ProxyState == EProxyCreationState::Created;
}

bool FMassPrimitiveRenderStateHelper::IsRenderStateDelayed() const
{
	return ProxyState == EProxyCreationState::Delayed;
}

EMassRenderStatePreCreateResult FMassPrimitiveRenderStateHelper::PreCreateRenderState()
{
	// Delayed entities are never tagged,
	// so the create query keeps matching them until the completion task resets the state to None.
	// The release below guards a force-completion path that could advance the job set without resetting the state.
	// CreateRenderState requires None on entry.
	if (IsRenderStateDelayed())
	{
		if (IsPSOPrecaching())
		{
			return EMassRenderStatePreCreateResult::Pending;
		}
		ReleaseRenderState(nullptr);
	}
	return EMassRenderStatePreCreateResult::Ready;
}

void FMassPrimitiveRenderStateHelper::OnCreateGatedOut()
{
	// The gate reads state that can change behind the entity's back, r.DetailMode for one, and only an invalidation re-runs it.
	bCreateGatedOut = true;
	bRenderStateDirty = false;
}

EMassRenderStateCreateResult FMassPrimitiveRenderStateHelper::CreateRenderStateAfterGate(FMassCreateRenderStateContext& Context)
{
	bCreateGatedOut = false;
	bRenderStateDirty = false;

	return CreatePrimitiveRenderState(Context);
}

EMassRenderStateCreateResult FMassPrimitiveRenderStateHelper::CreatePrimitiveRenderState(FMassCreateRenderStateContext& Context)
{
	// Must run before CreateRenderState, whose precache-strategy branch depends on this job set.
	// Both calls are no-ops on a retry or once precached.
	MarkPrecachePSOsRequired();
	PrecachePSOs();
	CreateRenderState(&Context.GetPrimitiveContext());

	// A creation that ended Delayed, or produced no proxy at all,
	// keeps the entity in the create query for another attempt.
	return IsRenderStateCreated() ? EMassRenderStateCreateResult::Done : EMassRenderStateCreateResult::Pending;
}

EMassRenderStateApplyResult FMassPrimitiveRenderStateHelper::ApplyChangesInPlace(const EMassRenderStateChange Changes, FMassUpdateRenderStateContext& Context)
{
	// One entity resolution for the per-entity fragments a move reads.
	const FMassEntityView EntityView(GetEntityManager(), EntityHandle);
	const FMassPrimitiveRenderPose RenderPose = GetRenderPose(EntityView);
	FMassRenderPrimitiveFragment& RenderPrimitiveFragment = GetMutableRenderPrimitiveFragment(EntityView);
	RefreshFromFragments(Changes, EntityView, RenderPose.Transform, RenderPrimitiveFragment);

	// The changes the live proxy takes in place.
	// Whatever is left moved fields the proxy copied at construction.
	EMassRenderStateChange Remaining = Changes;
	if (EnumHasAnyFlags(Remaining, EMassRenderStateChange::Transform))
	{
		UpdateTransform(RenderPose, RenderPrimitiveFragment);
		EnumRemoveFlags(Remaining, EMassRenderStateChange::Transform);
	}
#if WITH_EDITOR
	if (EnumHasAnyFlags(Remaining, EMassRenderStateChange::Selection))
	{
		UpdateSelection();
		EnumRemoveFlags(Remaining, EMassRenderStateChange::Selection);
	}
	if (EnumHasAnyFlags(Remaining, EMassRenderStateChange::LevelEditingState))
	{
		UpdateLevelInstanceEditingState();
		EnumRemoveFlags(Remaining, EMassRenderStateChange::LevelEditingState);
	}
#endif // WITH_EDITOR

	if (Remaining == EMassRenderStateChange::None)
	{
		return EMassRenderStateApplyResult::Applied;
	}

	// A full rebuild changes mesh, materials, or visual flags feeding the PSO collect, so precaching must re-arm here.
	// A creation delayed on the stale collect is dropped with it.
	// ApplyChanges drops the rebuild behind a closed gate, and the delayed state would then wait out the stale job set.
	if (IsRenderStateDelayed())
	{
		ReleaseRenderState(nullptr);
	}
	InvalidatePSOPrecache();
	return EMassRenderStateApplyResult::RebuildProxy;
}

bool FMassPrimitiveRenderStateHelper::PreInvalidateRenderState()
{
	// Nothing without live or delayed render state or a gated-out creation: this also runs from a PSO callback that may land after the entity died,
	// and from inside the create pass, where a tag removal would cancel the tag the pass is adding.
	if ((IsRenderStateCreated() || IsRenderStateDelayed() || bCreateGatedOut) && !bRenderStateDirty)
	{
		check(IsInGameThread());
		return true;
	}
	return false;
}

void FMassPrimitiveRenderStateHelper::PostInvalidateRenderState()
{
	// The release within the notifying frame guarantees no further dispatch through the stale material state.
	// The rebuild lands on the next create pass,
	// the same one-frame gap the RenderStateDirty signal path always had.
	// The release also cleared the gated-out state, so the next create pass runs the gate again.
	// Set after the release, which resets the flag:
	// dirty means "destroyed, rebuild pending" until the create path clears it.
	bRenderStateDirty = true;

	if (UMassSignalSubsystem* SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(GetWorld()))
	{
		SignalSubsystem->SignalEntity(UE::Mass::Signals::RenderStateDirty, EntityHandle);
	}
}

bool FMassPrimitiveRenderStateHelper::ShouldCreateRenderState() const
{
	const FMassRenderPrimitiveFragment& RenderPrimitiveFragment = GetRenderPrimitiveFragment();

	if (!FApp::CanEverRender())
	{
		return false;
	}

	// If the detail mode setting allows it, add it to the scene.
	const bool bDetailModeAllowsRendering = RenderPrimitiveFragment.DetailMode <= GetCachedScalabilityCVars().DetailMode;
	if (!bDetailModeAllowsRendering)
	{
		return false;
	}

	const FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	// Mirrors USceneComponent::ShouldRender: the game hidden flag only applies in a world that uses it,
	// so an editor world keeps the proxy of a hidden-in-game primitive.
	const UWorld* World = GetWorld();
	const bool bHiddenInWorld = SceneProxyDesc.bIsHidden && (!World || World->UsesGameHiddenFlags());
	const bool bShouldCreateRenderState = (RenderPrimitiveFragment.bIsVisible && !bHiddenInWorld) || SceneProxyDesc.bCastHiddenShadow || SceneProxyDesc.bAffectIndirectLightingWhileHidden || SceneProxyDesc.bRayTracingFarField;
	return bShouldCreateRenderState;
}

bool FMassPrimitiveRenderStateHelper::IsRegistered() const
{
	// If the Mass entity is created it is because the element is registered in the world/scene
	return true;
}

bool FMassPrimitiveRenderStateHelper::IsUnreachable() const
{
	const UObject* OwnerPtr = GetEntityManager().GetOwner();
	return !OwnerPtr || OwnerPtr->IsUnreachable();
}

bool FMassPrimitiveRenderStateHelper::IsStaticMobility() const
{
	// As the component path: the streamer then checks every async read of the published bounds for coherence,
	// and the answer stays off the entity manager, which the streamer's async refresh task must not reach.
	return false;
}

bool FMassPrimitiveRenderStateHelper::IsMipStreamingForced() const
{
	return false;
}

UWorld* FMassPrimitiveRenderStateHelper::GetWorld() const
{
	return Super::GetWorld();
}

FSceneInterface* FMassPrimitiveRenderStateHelper::GetScene() const
{
	return Super::GetScene();
}

bool FMassPrimitiveRenderStateHelper::IsFirstPersonRelevant() const
{
	return GetSceneProxyDesc().IsFirstPersonRelevant();
}

FPrimitiveComponentId FMassPrimitiveRenderStateHelper::GetPrimitiveSceneId() const
{ 
	return PrimitiveSceneData.PrimitiveSceneId;
}

FPrimitiveSceneProxy* FMassPrimitiveRenderStateHelper::GetSceneProxy() const
{
	return PrimitiveSceneData.SceneProxy;
}

void FMassPrimitiveRenderStateHelper::MarkRenderStateDirty()
{
	InvalidateRenderState(nullptr);
}

TNotNull<const UScriptStruct*> FMassPrimitiveRenderStateHelper::GetSceneProxyCreatedTagType() const
{
	return FMassSceneProxyCreatedTag::StaticStruct();
}

void FMassPrimitiveRenderStateHelper::DestroyRenderState()
{
	// Not every engine sweep pairs this teardown with a CreateRenderState (UStaticMesh::PreEditChange for one),
	// and a static mesh kind leaves the editor's mesh-to-component lookup with its proxy, so no later sweep finds it.
	// A sweep that recreates the proxy itself gets that proxy rebuilt once more by the passes.
	// A gated-out primitive goes through the invalidation too: a bare destroy would drop the gated-out state and keep the created tag,
	// so no later sweep would run its gate again.
	if (IsRenderStateCreated() || bCreateGatedOut)
	{
		InvalidateRenderState(nullptr);
	}
	else
	{
		DestroyRenderState(nullptr);
	}
}

FTransform FMassPrimitiveRenderStateHelper::GetTransform() const
{
	return GetRenderPose(FMassEntityView(GetEntityManager(), EntityHandle)).Transform;
}

FMassPrimitiveRenderPose FMassPrimitiveRenderStateHelper::GetRenderPose(const FMassEntityView& EntityView) const
{
	return FMassPrimitiveRenderPose
		{
			.Transform = EntityView.GetFragmentData<FTransformFragment>().GetTransform(),
			.bRenderOnly = UE::MassEngine::Mesh::HasRenderOnlyPose(EntityView),
		};
}

const FBoxSphereBounds& FMassPrimitiveRenderStateHelper::GetBounds() const
{
	return SceneDesc.Bounds;
}

const FBoxSphereBounds& FMassPrimitiveRenderStateHelper::GetFragmentWorldBounds() const
{
	const FMassRenderPrimitiveFragment& RenderPrimitiveFragment = GetRenderPrimitiveFragment();
	return RenderPrimitiveFragment.WorldBounds;
}

FName FMassPrimitiveRenderStateHelper::GetMeshDrawCommandStatsCategory() const
{
	static const FName NAME_FMassPrimitiveRenderStateHelper(TEXT("FMassPrimitiveRenderStateHelper"));
	return NAME_FMassPrimitiveRenderStateHelper;
}

bool FMassPrimitiveRenderStateHelper::HasStreamableRenderAssets() const
{
	return false;
}

void FMassPrimitiveRenderStateHelper::NotifyStreamingPrimitiveUpdated() const
{
	// Skipped while the primitive waits in the streamer's pending list.
	if (HasStreamableRenderAssets() && !StreamingState.IsIgnoreStreamingManagerUpdate())
	{
		if (FStreamingManagerCollection* Collection = IStreamingManager::Get_Concurrent())
		{
			Collection->NotifyPrimitiveUpdated_Concurrent(this);
		}
	}
}

void FMassPrimitiveRenderStateHelper::DetachFromStreamingManager()
{
	if (StreamingState.IsAttachedToStreamingManager())
	{
		check(IsInGameThread());
		IStreamingManager::Get().NotifyPrimitiveDetached(this);
	}
}

void FMassPrimitiveRenderStateHelper::GetPrimitiveStats(FPrimitiveStats& PrimitiveStats) const
{
}

UObject* FMassPrimitiveRenderStateHelper::GetUObject()
{
	return GetEntityManager().GetOwner();
}

const UObject* FMassPrimitiveRenderStateHelper::GetUObject() const
{
	return GetEntityManager().GetOwner();
}

FMatrix FMassPrimitiveRenderStateHelper::GetRenderMatrix() const
{
	return GetTransform().ToMatrixWithScale();
}

float FMassPrimitiveRenderStateHelper::GetLastRenderTimeOnScreen() const
{
	return PrimitiveSceneData.GetLastRenderTimeOnScreen();
}

void FMassPrimitiveRenderStateHelper::SetCollisionEnabled(const bool bInCollisionEnabled)
{
	FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	SceneProxyDesc.bCollisionEnabled = bInCollisionEnabled;
}

#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
void FMassPrimitiveRenderStateHelper::OnPrecacheFinished(int32 JobSetThatJustCompleted)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_PSOPrecacheFinishedTask);
	int32 CurrJobSetCompleted = LatestPSOPrecacheJobSetCompleted.load();
	while (CurrJobSetCompleted < JobSetThatJustCompleted && !LatestPSOPrecacheJobSetCompleted.compare_exchange_weak(CurrJobSetCompleted, JobSetThatJustCompleted)) {}

	// A superseded job set (an invalidate started a newer one) must not rebuild:
	// the newest completion owns the render state.
	if (JobSetThatJustCompleted < LatestPSOPrecacheJobSet)
	{
		return;
	}

	// A Delayed proxy was never created, so the full dirty pass (destroy, signal, tag removal) has nothing to do:
	// resetting the state re-admits the entity through the create pass, which never tagged it in the first place.
	if (ProxyState == EProxyCreationState::Delayed)
	{
		ProxyState = EProxyCreationState::None;
		return;
	}

	// Fallback-material case: a real proxy must rebuild with its final materials.
	// Without one there is nothing to rebuild: the proxy went with a rebuild whose create pass gated the entity out,
	// or with the entity itself, whose helper only waits in the release queue.
	if (IsRenderStateCreated())
	{
		MarkRenderStateDirty();
	}
}

void FMassPrimitiveRenderStateHelper::RequestRecreateRenderStateWhenPSOPrecacheFinished(const FGraphEventArray& PSOPrecacheCompileEvents)
{
	// If the proxy creation strategy relies on knowing when the precached PSO has been compiled,
	// schedule a task to mark the render state dirty when all PSOs are compiled so the proxy gets recreated.
	if (GetPSOPrecacheProxyCreationStrategy() != EPSOPrecacheProxyCreationStrategy::AlwaysCreate)
	{
		LatestPSOPrecacheJobSet++;
		if (PSOPrecacheCompileEvents.IsEmpty())
		{
			// Nothing to compile: complete the job set inline,
			// otherwise IsPSOPrecaching stays true forever and a Delayed proxy never gets created.
			LatestPSOPrecacheJobSetCompleted = LatestPSOPrecacheJobSet;
		}
		else
		{
			// AsWeak() pins the FMassRenderStateHelper object only; see its class comment for the entity-liveness caveat.
			// This runs on the game thread because OnPrecacheFinished ends in MarkRenderStateDirty, which is game-thread-only.
			FFunctionGraphTask::CreateAndDispatchWhenReady(
				[WeakThis = StaticCastWeakPtr<FMassPrimitiveRenderStateHelper>(AsWeak()), JobSetThatCompletes = LatestPSOPrecacheJobSet]()
				{
					if (const TSharedPtr<FMassPrimitiveRenderStateHelper> Helper = WeakThis.Pin())
					{
						Helper->OnPrecacheFinished(JobSetThatCompletes);
					}
				}
				, TStatId()
				, &PSOPrecacheCompileEvents
				, ENamedThreads::GameThread);
		}
		// Inert on every reachable path: PrecachePSOs runs pre-proxy, so the state is None,
		// and CreateRenderStateAfterGate has cleared the gated-out state, so the invalidation guard passes on nothing here.
		// The inertness is load-bearing - removing this call lets the create pass's own precache
		// re-raise RenderStateDirty on every rebuild.
		MarkRenderStateDirty();
	}
	bPSOPrecacheCalled = true;
}

void FMassPrimitiveRenderStateHelper::SetupPrecachePSOParams(FPSOPrecacheParams& Params)
{
	const FPrimitiveSceneProxyDesc& SceneProxyDesc = GetSceneProxyDesc();
	//auto IsPrecomputedLightingValid = []() { return false; };
	Params.bRenderInMainPass = SceneProxyDesc.bRenderInMainPass;
	Params.bRenderInDepthPass = SceneProxyDesc.bRenderInDepthPass;
	Params.bStaticLighting = SceneProxyDesc.bHasStaticLighting;
	Params.bUsesIndirectLightingCache = Params.bStaticLighting && SceneProxyDesc.IndirectLightingCacheQuality != ILCQ_Off;// && (!IsPrecomputedLightingValid() || SceneProxyDesc.LightmapType == ELightmapType::ForceVolumetric);
	Params.bAffectDynamicIndirectLighting = SceneProxyDesc.bAffectDynamicIndirectLighting;
	Params.bCastShadow = SceneProxyDesc.CastShadow;
	// Custom depth can be toggled at runtime with PSO precache call so assume it might be needed when depth pass is needed
	// Ideally precache those with lower priority and don't wait on these (UE-174426)
	Params.bRenderCustomDepth = SceneProxyDesc.bRenderInDepthPass;
	Params.bCastShadowAsTwoSided = SceneProxyDesc.bCastShadowAsTwoSided;
	Params.SetMovable(IsMovableForPSOPrecache(SceneProxyDesc.Mobility));
	Params.SetStencilWriteMask(FRendererStencilMaskEvaluation::ToStencilMask(SceneProxyDesc.CustomDepthStencilWriteMask));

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

bool FMassPrimitiveRenderStateHelper::IsPSOPrecaching() const
{
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	// Consider as precaching when marked as required to do PSOs precaching (even if task has not been launched yet)
	return bPSOPrecacheRequired || (LatestPSOPrecacheJobSetCompleted != LatestPSOPrecacheJobSet);
#else
	return false;
#endif
}

bool FMassPrimitiveRenderStateHelper::UsePSOPrecacheFallbackMaterial() const
{
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	return IsPSOPrecaching() && GetPSOPrecacheProxyCreationStrategy() == EPSOPrecacheProxyCreationStrategy::UseFallbackMaterialUntilPSOPrecached;
#else
	return false;
#endif
}

bool FMassPrimitiveRenderStateHelper::CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority NewPSOPrecachePriority)
{
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	bool bPrecacheStillRunning = IsPSOPrecaching();

	ensure(!IsComponentPSOPrecachingEnabled() || bPSOPrecacheCalled || bPSOPrecacheRequired);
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
#else
	return false;
#endif
}


void FMassPrimitiveRenderStateHelper::MarkPrecachePSOsRequired()
{
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	if (bPSOPrecacheCalled || !FApp::CanEverRender() || !IsComponentPSOPrecachingEnabled())
	{
		return;
	}
	bPSOPrecacheRequired = true;
	PSOPrecacheRequestPriority = EPSOPrecachePriority::Medium;
#endif
}

void FMassPrimitiveRenderStateHelper::InvalidatePSOPrecache()
{
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	// Mirrors the engine FPSOPrecacheComponentData::Reset contract: the stale request IDs must not receive priority boosts.
	bPSOPrecacheCalled = false;
	PSOPrecacheRequestPriority = EPSOPrecachePriority::Medium;
	MaterialPSOPrecacheRequestIDs.Empty();
#endif
}

void FMassPrimitiveRenderStateHelper::PrecachePSOs()
{
#if !WITH_EDITOR && UE_WITH_PSO_PRECACHING
	if (!bPSOPrecacheRequired)
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(FMassPrimitiveRenderStateHelper::PrecachePSOs);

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
	bPSOPrecacheRequired = false;
#endif
}

UObject* FMassPrimitiveRenderStateHelper::GetOwner() const
{
	return GetEntityManager().GetOwner();
}

FString FMassPrimitiveRenderStateHelper::GetOwnerName() const
{
	return GetNameSafe(GetEntityManager().GetOwner());
}

FPrimitiveSceneProxy* FMassPrimitiveRenderStateHelper::CreateSceneProxy()
{
	return CreateSceneProxy(/*OutError*/nullptr);
}

//
// The primitive kinds that stream an asset override GetStreamingRenderAssetInfo.
FRenderAssetOwnerStreamingState& FMassPrimitiveRenderStateHelper::GetStreamingState() const
{
	return StreamingState;
}

ULevel* FMassPrimitiveRenderStateHelper::GetComponentLevel() const
{
	return nullptr;
}

IPrimitiveComponent* FMassPrimitiveRenderStateHelper::GetLODParentPrimitive() const
{
	return nullptr;
}

float FMassPrimitiveRenderStateHelper::GetMinDrawDistance() const
{
	return 0.0f;
}

float FMassPrimitiveRenderStateHelper::GetStreamingScale() const
{
	return 1.0f;
}

void FMassPrimitiveRenderStateHelper::OnRenderAssetFirstLodChange(const UStreamableRenderAsset* RenderAsset, int32 FirstLodIndex)
{
}

UStreamableRenderAsset* FMassPrimitiveRenderStateHelper::GetStreamableNaniteAsset() const
{
	return nullptr;
}

void FMassPrimitiveRenderStateHelper::GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const
{
}

#if WITH_EDITOR
HHitProxy* FMassPrimitiveRenderStateHelper::CreateMeshHitProxy(const int32 SectionIndex, const int32 MaterialIndex)
{
	if (GetEntityManager().GetFragmentDataPtr<FMassTypeElementFragment>(EntityHandle) != nullptr)
	{
		return new HTypeElementHandleHitProxy(GetEntityManager(), EntityHandle, MaterialIndex, SectionIndex);
	}
	return nullptr;
}
#endif // WITH_EDITOR

HHitProxy* FMassPrimitiveRenderStateHelper::CreatePrimitiveHitProxies(TArray<TRefCountPtr<HHitProxy>>& OutHitProxies)
{
#if WITH_EDITOR
	if (GetEntityManager().GetFragmentDataPtr<FMassTypeElementFragment>(EntityHandle) != nullptr)
	{
		HTypeElementHandleHitProxy* HitProxy = new HTypeElementHandleHitProxy(GetEntityManager(), EntityHandle);
		OutHitProxies.Add(HitProxy);
		return HitProxy;
	}
#endif // WITH_EDITOR
	return nullptr;
}

FPrimitiveMaterialPropertyDescriptor FMassPrimitiveRenderStateHelper::GetUsedMaterialPropertyDesc(const EShaderPlatform InShaderPlatform) const
{
	return FPrimitiveComponentHelper::GetUsedMaterialPropertyDesc(*this, InShaderPlatform);
}