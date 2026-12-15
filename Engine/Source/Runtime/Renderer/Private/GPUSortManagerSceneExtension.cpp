// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GPUSortManagerSceneExtension.h"
#include "FXSystem.h"
#include "GPUSortManager.h"
#include "ScenePrivate.h"

IMPLEMENT_SCENE_EXTENSION(FGPUSortManagerSceneExtension);

bool FGPUSortManagerSceneExtension::ShouldCreateExtension(FScene& InScene)
{
	return InScene.GetFXSystem() != nullptr && UE::FX::SceneExtension::ShouldCreateForNewScene();
}

FGPUSortManagerSceneExtension::FGPUSortManagerSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
	, Manager(new FGPUSortManager(InScene.GetShaderPlatform()))
{
}

FGPUSortManagerSceneExtension::~FGPUSortManagerSceneExtension() = default;

FGPUSortManagerSceneExtension::FManagers FGPUSortManagerSceneExtension::GetManagers(const FScene* Scene, FFXSystemInterface* FXSystem)
{
	FManagers Managers;
	if (FXSystem)
	{
		if (FGPUSortManager* FXSystemManager = FXSystem->GetGPUSortManager())
		{
			Managers.Add(FXSystemManager);
		}
		if (const FGPUSortManagerSceneExtension* Extension = Scene ? Scene->GetExtensionPtr<FGPUSortManagerSceneExtension>() : nullptr)
		{
			Managers.AddUnique(Extension->GetManager());
		}
	}
	return Managers;
}
