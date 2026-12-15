// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_CASCADE_SCENE_EXTENSION

#include "SceneExtensions.h"

#include <atomic>

class FFXSystem;
class FFXSystemInterface;
class FSceneInterface;

namespace UE::Cascade::SceneExtension
{
	FFXSystemInterface* CreateFXSystemStub();
}

/** Owns a scene's Cascade FX system in place of the FX system set when fx.SceneExtension.Enable is on. */
class FCascadeSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(, FCascadeSceneExtension);

public:
	static bool ShouldCreateExtension(FScene& InScene);

	explicit FCascadeSceneExtension(FScene& InScene);
	virtual ~FCascadeSceneExtension() override;

	virtual void InitExtension(FScene& InScene) override;
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;

	/** Game or render thread. Null once detached from the world. */
	static FFXSystem* FindFXSystem(FSceneInterface& Scene);

	/** Game thread. Called when the FX system set is marked pending kill. */
	static void DetachFromWorld_GameThread(FSceneInterface& Scene);

private:
	void Detach_GameThread();

	FFXSystem* FXSystem = nullptr;
	TSharedPtr<FFXSystem, ESPMode::ThreadSafe> FXSystemOwner;
	std::atomic<bool> bDetached = false;
	/** Render thread. Set in queue order, so frames queued before the detach still run the FX system. */
	bool bRenderDetached = false;
};

#endif // WITH_CASCADE_SCENE_EXTENSION
