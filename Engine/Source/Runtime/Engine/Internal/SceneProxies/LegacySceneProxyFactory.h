// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

class FLightSceneProxy;
struct FDirectionalLightSceneProxyDesc;
struct FPointLightSceneProxyDesc;
struct FRectLightSceneProxyDesc;
struct FSpotLightSceneProxyDesc;

/**
 * Creates the built-in scene proxies, which the renderer implements, for owners that still hold a proxy pointer.
 * Reached through FSceneInterface::GetLegacySceneProxyFactory, which returns null for scenes that never render.
 * This is a transitional shim, not the intended workflow: creators are removed as their owners move to the state stream.
 */
class ILegacySceneProxyFactory
{
public:
	virtual ~ILegacySceneProxyFactory() = default;

	[[nodiscard]] virtual FLightSceneProxy* CreatePointLightSceneProxy(const FPointLightSceneProxyDesc& Desc) = 0;
	[[nodiscard]] virtual FLightSceneProxy* CreateSpotLightSceneProxy(const FSpotLightSceneProxyDesc& Desc) = 0;
	[[nodiscard]] virtual FLightSceneProxy* CreateRectLightSceneProxy(const FRectLightSceneProxyDesc& Desc) = 0;
	[[nodiscard]] virtual FLightSceneProxy* CreateDirectionalLightSceneProxy(const FDirectionalLightSceneProxyDesc& Desc) = 0;
};
