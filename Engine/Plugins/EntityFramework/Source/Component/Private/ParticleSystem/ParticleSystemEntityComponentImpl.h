// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Box.h"
#include "Math/BoxSphereBounds.h"
#include "Math/Transform.h"
#include "NiagaraScalabilityStateProvider.h"
#include "NiagaraSystemRuntimeRequirement.h"
#include "NiagaraUserRedirectionParameterStore.h"
#include "ParticleSystem/ParticleSystemEntityComponentBaseImpl.h"
#include "PrimitiveSceneDesc.h"
#include "PrimitiveSceneInfoData.h"
#include "RenderCommandFence.h"
#include "SceneTypes.h"
#include "Streaming/RenderAssetOwnerStreamingState.h"
#include "Templates/SharedPointer.h"
#include "UpdateConnector.h"
#include "UObject/ObjectPtr.h"

class FNiagaraSystemInstanceController;
class FSceneInterface;
class UNiagaraSystem;
struct FNDIArrayParameterOwner;

/**
 * Hosts the simulation directly, with no UNiagaraComponent and no proxy actor: it owns its Niagara instance and
 * registers its own primitive with the scene. Only viable for assets that require nothing of their owner, see
 * UNiagaraSystem::GetRuntimeRequirements. Distance, visibility and budget culled as an
 * INiagaraScalabilityStateProvider.
 */
struct FParticleSystemEntityComponentImpl : public FParticleSystemEntityComponentBaseImpl, public IPrimitiveComponent, public INiagaraScalabilityStateProvider
{
	/** Everything this host can provide its system: no attach component, no component tick, no cull proxy. */
	static constexpr ENiagaraSystemRuntimeRequirement OwnerCapabilities = ENiagaraSystemRuntimeRequirement::None;

	using FParticleSystemEntityComponentBaseImpl::FParticleSystemEntityComponentBaseImpl;

	virtual ~FParticleSystemEntityComponentImpl() override;

	virtual void Initialize() override;
	virtual void Shutdown() override;
	virtual bool IsInitialized() const override;
	virtual ENiagaraSystemRuntimeRequirement GetCapabilities() const override { return OwnerCapabilities; }
	virtual void SetWorldTransform(const FTransform& InTransform) override;
	virtual bool WantsWorldTransform() const override;

	virtual void Activate(bool bReset) override;
	virtual void Deactivate() override;
	virtual void DeactivateImmediate() override;

	virtual void SetVariableArrayBool(FName InName, TConstArrayView<bool> InValues) override;
	virtual void SetVariableArrayInt32(FName InName, TConstArrayView<int64> InValues) override;
	virtual void SetVariableArrayFloat(FName InName, TConstArrayView<double> InValues) override;
	virtual void SetVariableArrayVec2(FName InName, TConstArrayView<FVector2f> InValues) override;
	virtual void SetVariableArrayVec3(FName InName, TConstArrayView<FVector3f> InValues) override;
	virtual void SetVariableArrayPosition(FName InName, TConstArrayView<FVector> InValues) override;
	virtual void SetVariableArrayColor(FName InName, TConstArrayView<FLinearColor> InValues) override;

	virtual bool HasPositionArrayParameter(FName InName) const override;

	virtual UNiagaraComponent* GetNiagaraComponent() const override { return nullptr; }
	virtual FPrimitiveSceneProxy* GetDebugSceneProxy() const override { return PrimitiveSceneData.SceneProxy; }
	virtual TOptional<FTransform> GetDebugWorldTransform() const override;
	virtual EParticleSystemHostActivity GetDebugActivity() const override;
#if WITH_DEV_AUTOMATION_TESTS
	virtual void SetDebugFinishing() override { bDebugFinishing = true; }
#endif

	virtual IPrimitiveComponent* GetPrimitiveComponentInterface() override { return this; }

	virtual void RebuildAfterUpdateContextReset() override;
	virtual void DestroyInstanceOnRequest() override;

#if WITH_EDITOR
	virtual void SetHiddenInEditor(bool bInHidden) override;
	virtual void SetRenderAsSelected(bool bInSelected) override;
	virtual void ResetInLevel() override;
#endif // WITH_EDITOR

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) override;

	virtual void OnOwnerBeginDestroy() override;
	virtual bool IsReadyForOwnerFinishDestroy() const override;
	virtual void OnOwnerFinishDestroy() override;
	virtual void BeginDeferredDelete() override;

	//~ Begin INiagaraScalabilityStateProvider
	// The public Activate/Deactivate are genuine calls from the owner; these carry the manager's
	// bIsScalabilityCull semantics. Same split as UNiagaraComponent.
	virtual void ScalabilityActivate(bool bReset, bool bIsScalabilityCull) override { ActivateInternal(bReset, bIsScalabilityCull); }
	virtual void ScalabilityDeactivate(bool bIsScalabilityCull) override { DeactivateInternal(bIsScalabilityCull); }
	virtual void ScalabilityDeactivateImmediate(bool bIsScalabilityCull) override { DeactivateImmediateInternal(bIsScalabilityCull); }
	virtual void ScalabilitySetPaused(bool bPaused, bool bIsScalabilityCull) override { SetPausedInternal(bPaused, bIsScalabilityCull); }
	virtual void ScalabilityUnregister() override { UnregisterWithScalabilityManager(); }

	virtual FBoxSphereBounds GetScalabilityBounds() const override;
	virtual bool HasSceneProxy() const override { return PrimitiveSceneData.SceneProxy != nullptr; }
	virtual bool ShouldAddToScene() const override { return bVisible; }
	virtual float GetScalabilityLastRenderTime() const override { return PrimitiveSceneData.GetLastRenderTime(); }
	virtual void SetScalabilityLastRenderTime(float TimeSeconds) override { PrimitiveSceneData.SetLastRenderTime(TimeSeconds); }

	// CreateScalabilityCullProxy and DestroyScalabilityCullProxy stay no-ops: UNiagaraCullProxyComponent renders
	// through a culled UNiagaraComponent's own proxy, so there is nothing here to stand in for.

	virtual FString GetScalabilityDebugName() const override;
	//~ End INiagaraScalabilityStateProvider

protected:
	virtual FNiagaraUserRedirectionParameterStore* GetOverrideParameters() override { return &OverrideParameters; }
	virtual FNiagaraSystemInstanceController* GetSystemInstanceController() override { return SystemInstanceController.Get(); }

	//~ Begin IPrimitiveComponent
	// Implemented mainly for texture streaming: without it the streaming manager never asks this host what its
	// emitters use. Proxy creation stays with us rather than the scene, so CreateSceneProxy is never called.
	virtual bool IsRenderStateCreated() const override { return bRenderStateCreated; }
	virtual bool IsRenderStateDirty() const override { return bRenderStateDirty; }
	virtual bool ShouldCreateRenderState() const override { return true; }
	virtual bool IsRegistered() const override { return bRenderStateCreated; }
	virtual bool IsUnreachable() const override;
	virtual bool IsStaticMobility() const override { return false; }
	virtual bool IsMipStreamingForced() const override { return false; }

	virtual UWorld* GetWorld() const override;
	virtual FSceneInterface* GetScene() const override;
	virtual FPrimitiveComponentId GetPrimitiveSceneId() const override { return PrimitiveSceneData.PrimitiveSceneId; }
	virtual FPrimitiveSceneProxy* GetSceneProxy() const override { return PrimitiveSceneData.SceneProxy; }
	virtual void GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials = false) const override;
	virtual void MarkRenderStateDirty() override;
	virtual void DestroyRenderState() override;
	virtual void CreateRenderState(FRegisterComponentContext* Context) override;
	virtual FString GetName() const override;
	virtual FString GetFullName() const override;
	virtual FTransform GetTransform() const override { return WorldTransform; }
	virtual const FBoxSphereBounds& GetBounds() const override { return PrimitiveSceneDesc.Bounds; }
	virtual float GetLastRenderTimeOnScreen() const override { return PrimitiveSceneData.GetLastRenderTimeOnScreen(); }
	virtual void GetPrimitiveStats(FPrimitiveStats& PrimitiveStats) const override {}
	virtual UObject* GetUObject() override;
	virtual const UObject* GetUObject() const override;

	/** No PSO precache path yet, so a material swap does not warm its shaders. */
	virtual void PrecachePSOs() override {}

	virtual UObject* GetOwner() const override;
	virtual FString GetOwnerName() const override;

	/** Never called: this implementation creates its own proxy before registering the primitive. */
	virtual FPrimitiveSceneProxy* CreateSceneProxy() override { return nullptr; }

	virtual FRenderAssetOwnerStreamingState& GetStreamingState() const override { return StreamingState; }
	virtual ULevel* GetComponentLevel() const override;
	virtual IPrimitiveComponent* GetLODParentPrimitive() const override { return nullptr; }
	virtual float GetMinDrawDistance() const override { return 0.0f; }
	virtual float GetStreamingScale() const override { return 1.0f; }
	virtual UStreamableRenderAsset* GetStreamableNaniteAsset() const override { return nullptr; }
	virtual void OnRenderAssetFirstLodChange(const UStreamableRenderAsset* RenderAsset, int32 FirstLodIndex) override {}

	virtual void GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const override;

#if WITH_EDITOR
	virtual HHitProxy* CreateMeshHitProxy(int32 SectionIndex, int32 MaterialIndex) override;
#endif
	virtual HHitProxy* CreatePrimitiveHitProxies(TArray<TRefCountPtr<HHitProxy>>& OutHitProxies) override;
	//~ End IPrimitiveComponent

private:
	//~ Begin activation internals
	// Split out so a scalability call is not mistaken for the owner asking, which is what decides whether the
	// effect leaves the manager.
	void ActivateInternal(bool bReset, bool bIsScalabilityCull);
	void DeactivateInternal(bool bIsScalabilityCull);
	void DeactivateImmediateInternal(bool bIsScalabilityCull);

	/** Only scalability can pause this host, so there is no user pause state to merge with. */
	void SetPausedInternal(bool bInPaused, bool bIsScalabilityCull);
	//~ End activation internals

	//~ Begin scalability registration
	bool IsRegisteredWithScalabilityManager() const;
	void RegisterWithScalabilityManager();
	void UnregisterWithScalabilityManager();

	/** Whether this effect should be culled before its instance is even created. Only ever true for SpawnOnly effect types. */
	bool ShouldPreCull() const;
	//~ End scalability registration

	/** Seeds the override store from the asset's exposed parameters. Must run before any parameter is written. */
	void CopyParametersFromAsset();

#if WITH_EDITOR
	/** The asset's exposed parameters changed layout, so the store copied from them is stale. Rebuilds it, and restarts a playing effect. */
	void OnAssetExposedParametersChanged();

	/** Bound in Initialize and removed in Shutdown, against Asset, which only Shutdown clears. */
	FDelegateHandle AssetExposedParametersChangedHandle;
#endif

	/** Creates the controller if there is not already one. Returns true when it created one. */
	bool CreateSystemInstance();

	/** Deactivates and releases the controller. Ordering matters; the controller asserts unless the instance is complete. */
	void DestroySystemInstance();

	/**
	 * Drops the raw callbacks bound into the instance, which outlives both the controller and this object. Must run
	 * before Release hands it to the deferred deletion queue, or it is a use-after-free.
	 */
	void UnbindSystemInstanceDelegates();

	void OnSystemComplete(bool bExternalCompletion);

	/** Describes this host to the array function library: the override store plus the LWC tile origin. */
	FNDIArrayParameterOwner MakeArrayParameterOwner() const;

	//~ Begin deferred activation
	// The owner's transform connector is signal driven and cannot pump a retry, so this registers a dependency-free
	// node instead, and only while there is something to wait for.
	void BeginPendingActivation(bool bReset);
	void EndPendingActivation();
	void TickPendingActivation(float DeltaTime);

	/** The only writer of bRestartOnRebuildRequest, which in the editor also follows the asset's next compile. */
	void SetRestartOnRebuildRequest(bool bInRestartOnRebuildRequest);

#if WITH_EDITOR
	/**
	 * A destroy request with no rebuild request after it - FNiagaraEditorUtilities::KillSystemInstances, before an emitter
	 * list edit - would otherwise leave a playing effect stopped. The compile that follows the edit brings it back.
	 */
	void OnAssetCompiledWhileAwaitingRestart(UNiagaraSystem* CompiledSystem);

	FDelegateHandle OnAssetCompiledHandle;
	TWeakObjectPtr<UNiagaraSystem> OnAssetCompiledSystem;
#endif

	FUpdateConnector PendingActivationConnector;
	//~ End deferred activation

	/** User parameter overrides, owned here because there is no component to hold them. */
	FNiagaraUserRedirectionParameterStore OverrideParameters;

	TObjectPtr<UNiagaraSystem> Asset;

	TSharedPtr<FNiagaraSystemInstanceController, ESPMode::ThreadSafe> SystemInstanceController;

	/** Absolute world space, unlike FNiagaraSystemInstance::WorldTransform which is stored tile relative. */
	FTransform WorldTransform = FTransform::Identity;

	//~ Begin rendering
	// Registered with a hand built FPrimitiveSceneDesc and a proxy we create ourselves, following the Cascade state
	// stream host rather than letting the scene call CreateSceneProxy.
	void CreateRenderStateInternal();
	void RecreateRenderState();

	/** Tells the streaming manager to re-read this primitive, which is what makes GetStreamingRenderAssetInfo run. */
	void ConditionalNotifyStreamingPrimitiveUpdated_Concurrent() const;

	void OnPostTick();

	/** Host state the instance carries but does not compute, and the only place anything outside this module can read it. */
	void PushHostStateToInstance();

	void SendRenderDynamicData();

	/** Marks this host for the world's end of frame flush, queuing it if it is not queued already. */
	void MarkRenderDynamicDataDirty();

	/** Drops a queued send. Anything that destroys the proxy or frees this host must call it first. */
	void CancelPendingRenderDynamicData();

	friend struct FParticleSystemRenderDynamicDataQueue;

	/** Pushes bounds and transform to the scene. Cheap relative to recreating the render state. */
	void UpdatePrimitiveTransform();

	FBoxSphereBounds CalcLocalBounds() const;

	/** The local and world bounds the primitive is registered with: CalcLocalBounds, or world-sized for bAlwaysRender. */
	void CalcPrimitiveBounds(FBoxSphereBounds& OutLocalBounds, FBoxSphereBounds& OutBounds) const;

	/** Must outlive RemovePrimitive and the render command flush that follows it. */
	FPrimitiveSceneInfoData PrimitiveSceneData;
	FPrimitiveSceneDesc PrimitiveSceneDesc;
	FCustomPrimitiveData CustomPrimitiveData;

	/** Held until the render thread has finished detaching the primitive, so PrimitiveSceneData outlives it. */
	FRenderCommandFence RenderCommandFence;

	mutable FRenderAssetOwnerStreamingState StreamingState;

	/** Bounds the scene currently knows about. The transform is only pushed when the simulation escapes them. */
	FBox CurrLocalBounds = FBox(ForceInit);
	float TimeSinceForceUpdateTransform = 0.0f;

	/** GFrameCounter at the last OnPostTick. A transform set after it in the same frame is pushed straight to the scene. */
	uint64 LastPostTickFrame = 0;

	uint8 bRenderStateCreated : 1 = false;
	uint8 bRenderStateDirty : 1 = false;
	uint8 bRenderTransformDirty : 1 = false;

	/** Set while this host is in its world's end of frame send queue, which it stays in for as long as it keeps sending. */
	uint8 bRenderDynamicDataQueued : 1 = false;

	/** Set by a post tick and cleared by the flush that sends it: whether the queued host has a new frame to send. */
	uint8 bRenderDynamicDataDirty : 1 = false;

	/** Survives render state recreation, which rebuilds the proxy desc from scratch. */
	uint8 bVisible : 1 = true;

#if WITH_EDITOR
	/** Same reason as bVisible: the proxy bakes selection in when it is built, and this host builds one on every activation. */
	uint8 bSelected : 1 = false;
#endif
	//~ End rendering

	uint8 bActive : 1 = false;

	/** Stopped with particles left to finish, until the instance completes. Kept here because the instance's own state is written by its concurrent tick. */
	uint8 bFinishing : 1 = false;

	/**
	 * Set when a destroy request stopped this effect while it was playing, so the rebuild request that follows restarts
	 * it. That can be frames later, for a mesh build. Cleared by anything that decides the effect's state in between.
	 */
	uint8 bRestartOnRebuildRequest : 1 = false;

	/** Set while the manager is holding this effect down; a genuine Activate must then leave it alone. */
	uint8 bIsCulledByScalability : 1 = false;

	/** A paused instance does not tick, so OnPostTick cannot be relied on to push the transform. */
	uint8 bPausedByScalability : 1 = false;

	/** Set when Activate found the asset or world not ready, usually still compiling. Retried from Update. */
	uint8 bAwaitingActivation : 1 = false;
	uint8 bActivateShouldResetWhenReady : 1 = false;

#if WITH_DEV_AUTOMATION_TESTS
	/** See SetDebugFinishing. Cleared by the same activations and immediate stops that end a real finish. */
	uint8 bDebugFinishing : 1 = false;
#endif
};
