// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SceneExtensions.h"

#include <atomic>

class FFXSystemInterface;
class FNiagaraGpuComputeDispatch;
class FSceneInterface;

namespace UE::Niagara::SceneExtension
{
	FFXSystemInterface* CreateFXSystemStub();
}

/** Owns a scene's Niagara GPU compute dispatcher in place of the FX system set when fx.SceneExtension.Enable is on. */
class FNiagaraSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(, FNiagaraSceneExtension);

public:
	static bool ShouldCreateExtension(FScene& InScene);

	explicit FNiagaraSceneExtension(FScene& InScene);
	virtual ~FNiagaraSceneExtension() override;

	virtual void InitExtension(FScene& InScene) override;
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;

	/** Game or render thread. Null once detached from the world. */
	static FNiagaraGpuComputeDispatch* FindDispatcher(FSceneInterface& Scene);

	/** Game thread. Called when the FX system set is marked pending kill. */
	static void DetachFromWorld_GameThread(FSceneInterface& Scene);

private:
	void Detach_GameThread();

	FNiagaraGpuComputeDispatch* Dispatcher = nullptr;
	TSharedPtr<FNiagaraGpuComputeDispatch, ESPMode::ThreadSafe> DispatcherOwner;
	std::atomic<bool> bDetached = false;
	/** Render thread. Set in queue order, so frames queued before the detach still run the dispatcher. */
	bool bRenderDetached = false;
};
