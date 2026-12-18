// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Subsystems/WorldSubsystem.h"
#include "MassRenderStateTeardown.generated.h"

enum class ERenderingAvailablePhase : uint8;
struct FMassEntityManager;

namespace UE::MassEngine::Mesh
{
	/**
	 * Destroys every remaining entity holding render state, releasing their scene proxies through the regular destroy observers, then flushes the resulting commands.
	 * Must run during world teardown after gameplay entity teardown completes and while the FScene is still alive.
	 * Proxies must leave the scene before it is deleted, because its destructor checks that no primitive remains.
	 * It must also run before entity manager deinitialization, which discards pending commands without running observers.
	 * Covers in particular the ISM group entities created by UMassInstantiateStaticMeshAndCreateISMRenderStateProcessor, which no gameplay teardown path owns.
	 * Every kind in the binding table is swept (meshes, lights and decals included),
	 * since their proxies must leave the scene before it is deleted too.
	 * The internal flushes are load-bearing: instance entities must be destroyed and their deferred commands drained before the linked group entities go away.
	 * Sequencing is owned by UMassRenderStateTeardownSubsystem below; call this directly only from a context that can prove the same ordering.
	 */
	void DestroyAllRenderStateEntities(FMassEntityManager& EntityManager);

	/**
	 * Calls FMassRenderStateHelper::InvalidateRenderState on every entity still holding render state of any kind.
	 * This destroys each primitive and decal proxy into one removal batch, and releases each light's state stream entity, rather than merely signaling,
	 * before UMassCreateRenderStateProcessor rebuilds them on its next tick: the renderer consumes the light deletions in the scene update that precedes the next render.
	 * The rebuild takes the same tag/archetype-consistent path a live visual-property change already uses.
	 * Not deferring the destroy matters here: this sweep also runs off a material shader-map recompile completing.
	 * A stale proxy must not survive to dispatch against the uniform state the recompile just replaced.
	 * Call only once whatever global state the refresh needs to observe has already changed.
	 * The removals go to the world's current scene, so run it before UWorld::RecreateScene releases the old one as well as after.
	 */
	void RefreshAllRenderStateEntities(FMassEntityManager& EntityManager);

#if WITH_EDITOR
	/**
	 * Calls FMassRenderStateHelper::OnRenderingAvailable on every entity holding render state of any kind,
	 * so the next create pass adds the proxies skipped while the process could not render.
	 */
	void RetrySkippedRenderStateEntities(FMassEntityManager& EntityManager);
#endif // WITH_EDITOR
}

/**
 * Owns the Mass-side reactions to engine-wide render-state invalidation, none of which any gameplay path owns:
 *
 * - Teardown: MassEngine's processors create render state entities (ISM groups in particular) with no gameplay owner.
 *   MassEngine therefore releases them when the world goes away.
 *   Runs on OnPostWorldCleanup rather than in Deinitialize, because subsystem deinitialization order is unspecified.
 *   By Deinitialize the entity subsystem's manager may already be gone.
 *   OnPostWorldCleanup fires before any subsystem deinitializes, with components already unregistered and the entity manager and FScene still alive.
 *   That is exactly the window DestroyAllRenderStateEntities requires.
 * - Refresh: Mass render-state helpers are neither UActorComponents nor IPrimitiveComponent AddImplementer registrants.
 *   They are therefore invisible to the FGlobalComponentReregisterContext and FGlobalComponentRecreateRenderStateContext sweeps.
 *   Such sweeps include package reload and r.CustomDepth-style CVar toggles.
 *   They also include a material shader-map recompile completing via UMaterial::PostEditChangeProperty.
 *   Subscribing to both classes' Destroyed delegates and refreshing every render-state entity closes that gap.
 *   In the editor the Created delegates are subscribed as well.
 *   A sweep's constructor takes every component out and then runs a scene update with only the Mass primitives left.
 *   The material editor's Apply reaches that update right after reconstructing the edited UMaterial in place,
 *   with the Mass mesh batches still pointing at the deleted material render proxy.
 *   Taking the Mass proxies down on entry, as the components are, keeps that update from re-caching through the freed proxy.
 *   Only editor paths delete a material render proxy out from under live mesh batches,
 *   so cooked builds skip that second sweep per context.
 *   Neither sweep is handed a raw pointer to a Mass-owned helper.
 * - Scene recreation: OnPreRecreateScene runs the refresh against the old scene, so every Mass proxy is out before UWorld::RecreateScene releases it.
 *   The Destroyed-delegate refresh cannot stand in for it: removing a proxy from the next scene goes through a scene-info pointer into the deleted one.
 *   A purged scene is a placeholder with no render scene, which UMassCreateRenderStateProcessor skips through UE::MassEngine::IsScenePurged.
 * - Rendering coming up late: a host that brings rendering up after content loaded broadcasts FCoreRenderDelegates::GetOnRenderingAvailable.
 *   Entities set up before then were tagged created without a proxy, so RetrySkippedRenderStateEntities sends them back to the create pass.
 */
UCLASS()
class UMassRenderStateTeardownSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

protected:
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual bool DoesSupportWorldType(EWorldType::Type WorldType) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void PreDeinitialize() override;
	virtual void Deinitialize() override;

	void OnPostWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources);
	void OnGlobalRenderStateInvalidation();
	void OnPreRecreateScene(UWorld* World);

	FDelegateHandle PostWorldCleanupHandle;
	FDelegateHandle GlobalReregisterDestroyedHandle;
	FDelegateHandle GlobalRecreateRenderStateDestroyedHandle;
	FDelegateHandle PreRecreateSceneHandle;

#if WITH_EDITOR
	void OnRenderingAvailable(ERenderingAvailablePhase Phase);

	FDelegateHandle RenderingAvailableHandle;
	FDelegateHandle GlobalReregisterCreatedHandle;
	FDelegateHandle GlobalRecreateRenderStateCreatedHandle;
#endif // WITH_EDITOR
};
