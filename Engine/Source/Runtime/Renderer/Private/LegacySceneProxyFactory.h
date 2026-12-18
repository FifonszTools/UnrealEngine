// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SceneProxies/LegacySceneProxyFactory.h"

class FLegacySceneProxyFactory final : public ILegacySceneProxyFactory
{
public:
	virtual FLightSceneProxy* CreatePointLightSceneProxy(const FPointLightSceneProxyDesc& Desc) override;
	virtual FLightSceneProxy* CreateSpotLightSceneProxy(const FSpotLightSceneProxyDesc& Desc) override;
	virtual FLightSceneProxy* CreateRectLightSceneProxy(const FRectLightSceneProxyDesc& Desc) override;
	virtual FLightSceneProxy* CreateDirectionalLightSceneProxy(const FDirectionalLightSceneProxyDesc& Desc) override;
};
