// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StateStream/StateStreamLightUtils.h"

#include "Components/LightComponent.h"

namespace UE::StateStream::Light
{
	TLightSceneDesc<FEntity> Private::MakeLightSceneDesc(ULightComponent* LightComponent)
	{
		return TLightSceneDesc<FEntity>
		{
			.EntityHandle = &LightComponent->GetStateStreamHandle(),
			.ComponentId = LightComponent->GetLightComponentId(),
			.LightTransform = MakeTransformComponent(LightComponent->GetComponentTransform(), LightComponent->GetLightPosition()),
			.SourceTypeId = GetClassTypeId(LightComponent->GetClass()),
			.ComponentMobility = LightComponent->Mobility
		};
	}

	FLightSceneProxy* Private::BuildLightSceneProxy(ULightComponent* LightComponent)
	{
		return LightComponent->CreateSceneProxy();
	}

	void Private::SetLightSceneProxy(ULightComponent* LightComponent, FLightSceneProxy* SceneProxy)
	{
		LightComponent->SceneProxy = SceneProxy;
	}

	void Private::ReleaseLightComponent(ULightComponent* LightComponent)
	{
		if (LightComponent->GetStateStreamHandle().IsHandleValid())
		{
			ReleaseLightEntity(LightComponent->GetStateStreamHandle(), LightComponent->SceneProxy);
		}
#if WITH_EDITOR
		else if (LightComponent->GetInvisibleLightStateStreamHandle().IsHandleValid())
		{
			ReleaseLightEntity(LightComponent->GetInvisibleLightStateStreamHandle(), nullptr);
		}
#endif
		LightComponent->SceneProxy = nullptr;
	}
}
