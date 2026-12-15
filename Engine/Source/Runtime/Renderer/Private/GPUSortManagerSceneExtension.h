// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "SceneExtensions.h"
#include "Templates/RefCounting.h"

class FFXSystemInterface;
class FGPUSortManager;

/** Owns the scene's GPU sort manager. Buffers are only allocated once clients add sort tasks. */
class FGPUSortManagerSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FGPUSortManagerSceneExtension);

public:
	using FManagers = TArray<FGPUSortManager*, TInlineAllocator<2>>;

	/** Only scenes whose Cascade and Niagara run as scene extensions sort through it. */
	static bool ShouldCreateExtension(FScene& InScene);

	explicit FGPUSortManagerSceneExtension(FScene& InScene);
	virtual ~FGPUSortManagerSceneExtension();

	FGPUSortManager* GetManager() const { return Manager.GetReference(); }

	/** The managers the renderer drives: the scene's, and the FX system's own. None without an FX system. */
	static FManagers GetManagers(const FScene* Scene, FFXSystemInterface* FXSystem);

private:
	TRefCountPtr<FGPUSortManager> Manager;
};
