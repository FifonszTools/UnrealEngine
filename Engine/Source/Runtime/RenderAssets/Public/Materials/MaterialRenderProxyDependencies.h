// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "CoreTypes.h"

#define UE_API RENDERASSETS_API

/** Compiles the detection of scene proxies that bake a material instance fallback proxy without a dependency scope (see FScene::AddPrimitive). Build-configuration only: it changes the layout of FPrimitiveSceneProxy, so it must not be overridden per module. */
#if UE_BUILD_SHIPPING || UE_BUILD_TEST
	#define UE_TEST_MATERIAL_PROXY_ELISION 0
#else
	#define UE_TEST_MATERIAL_PROXY_ELISION 1
#endif

class FPrimitiveSceneInfo;
class FSceneInterface;
class IPrimitiveComponent;
class UObject;

namespace UE::MaterialInstance
{

/** Queues dependents whose render state the material host marks dirty at the next drain, where marking is legal. Any thread. Engine's host takes UPrimitiveComponents only. */
UE_API void QueueFallbackProxyDependentDirty(TConstArrayView<UObject*> Dependents);

/**
 * Runs the work queued while it could not run: game-thread completion of proxies made off the game thread, their dependent flushes, then
 * the dependents to mark dirty. Game thread, at frame start. RenderAssets registers it to run from OnBeginFrame (and from the
 * core ticker in commandlets, which never broadcast it) in every host, once per frame, through a MainLoop step or, where a host has none,
 * the end of engine init; nothing else needs to call it.
 */
UE_API void DrainDeferredRenderProxyWork();

/** How many times DrainDeferredRenderProxyWork has run, to check a host drains once per frame. Game thread. */
UE_API uint64 GetDeferredRenderProxyDrainCount();

/**
 * Identifies who is currently baking material render proxy pointers into cached render state, so that
 * UMaterialInstance::GetRenderProxy() can register the dependent when handing out a fallback proxy.
 * Empty outside the baking scopes: per-frame dynamic fetches re-resolve every frame and pay nothing.
 */
struct FRenderProxyDependencyContext
{
	/** Scene-proxy construction (around IPrimitiveComponent::CreateSceneProxy): constructor-time bakes register per component. */
	const IPrimitiveComponent* ConstructingComponent = nullptr;

	/** Static-mesh bake (DrawStaticElements, parallel rendering thread): bakes register per primitive on the scene. */
	FSceneInterface* BakingScene = nullptr;
	FPrimitiveSceneInfo* BakingPrimitive = nullptr;

	/** Untrackable bake (light functions, owner-constructed scene proxies, Slate material resources): a proxy-less instance materializes instead of handing out a fallback that could go stale. */
	bool bForceMaterialize = false;
};

/** Tag selecting the force-materialize scope; mirrors EForceInit. */
enum EForceMaterializeRenderProxies { ForceMaterializeRenderProxies };

#if UE_TEST_MATERIAL_PROXY_ELISION
/** Per-thread count of fallback proxies handed out with no dependency context; owner-constructed scene proxies compare it across their construction to detect untracked bakes. */
UE_API uint32 GetUntrackedFallbackRenderProxyFetchCount();
#endif

/**
 * Threading contract for fallback-proxy dependents
 *
 * A bake that fetched a null proxy raises the instance's fallback flags under UMaterialInstance::RenderProxyMutex, releases it, then re-reads
 * the proxy under the dependent map's lock (MaterialInstance.cpp's component map or FScene::MaterialFallbackDependents) with the instance
 * mutex nested inside. Materialization publishes under the instance mutex, then reads the flags and takes the same map locks, so a null
 * re-read guarantees consumption while a non-null one makes the bake queue its own refresh. RF_BeginDestroyed is set before BeginDestroy's
 * snapshot, so a registration racing the purge is either purged or skips itself.
 *
 * Lock order: map or scene lock, then instance mutex. The instance mutex and the component-side lock are transactionally safe: Verse drives
 * instances from closed AutoRTFM transactions, which hold every lock until commit (there the flag section stays locked across the map lock,
 * harmless because a transaction is single-threaded and all map-then-instance paths are game-thread code). The scene lock stays a plain
 * critical section: transactions reach it only through a commit handler, and the render-thread re-read under it uses TryGetInstanceRenderProxy.
 * A render-thread bake may still stall on a transaction at its first fetch; per-frame render-side fetches read RenderThreadRenderProxy instead.
 */

/**
 * RAII scope installing the thread-local dependency context; saves and restores the previous value.
 *
 * Covers only work done synchronously on the installing thread: a GetRenderProxy() that the bake hands to a task, a ParallelFor body or a render command does not see the context and gets an untracked fallback.
 */
class FScopedRenderProxyDependent
{
public:
	UE_API explicit FScopedRenderProxyDependent(const IPrimitiveComponent* InConstructingComponent);
	UE_API FScopedRenderProxyDependent(FSceneInterface* InBakingScene, FPrimitiveSceneInfo* InBakingPrimitive);
	UE_API explicit FScopedRenderProxyDependent(EForceMaterializeRenderProxies);
	UE_API ~FScopedRenderProxyDependent();

	FScopedRenderProxyDependent(const FScopedRenderProxyDependent&) = delete;
	FScopedRenderProxyDependent& operator=(const FScopedRenderProxyDependent&) = delete;

private:
	FRenderProxyDependencyContext PreviousContext;
};

/** The calling thread's current dependency context. */
UE_API const FRenderProxyDependencyContext& GetRenderProxyDependencyContext();

} // namespace UE::MaterialInstance

#undef UE_API
