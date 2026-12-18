// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

class FMaterialRenderProxy;
class UTexture;
class UTextureLightProfile;

/**
 * Render handles name a texture or a material for the renderer. Producers create them; the thread building the proxy resolves them.
 * Facades over a pointer until textures and materials are render resource kinds (TRenderResourceHandle): then only their insides change.
 */

/** A texture for the renderer. Lifetime is the producer's: the handle keeps nothing alive. */
class FTextureRenderHandle
{
public:
	FTextureRenderHandle() = default;

	static FTextureRenderHandle FromTexture(const UTexture* InTexture)
	{
		FTextureRenderHandle Handle;
		Handle.Texture = InTexture;
		return Handle;
	}

	bool IsValid() const { return Texture != nullptr; }

	const UTexture* ResolveTexture() const { return Texture; }

	bool operator==(const FTextureRenderHandle&) const = default;

private:
	const UTexture* Texture = nullptr;
};

/** An IES light profile for the renderer. Lifetime is the producer's: the handle keeps nothing alive. */
class FLightProfileRenderHandle
{
public:
	FLightProfileRenderHandle() = default;

	static FLightProfileRenderHandle FromLightProfile(const UTextureLightProfile* InLightProfile)
	{
		FLightProfileRenderHandle Handle;
		Handle.LightProfile = InLightProfile;
		return Handle;
	}

	bool IsValid() const { return LightProfile != nullptr; }

	const UTextureLightProfile* ResolveTexture() const { return LightProfile; }

	bool operator==(const FLightProfileRenderHandle&) const = default;

private:
	const UTextureLightProfile* LightProfile = nullptr;
};

/** A material for the renderer, as its render proxy. Lifetime is the producer's: the handle keeps nothing alive. */
class FMaterialRenderHandle
{
public:
	FMaterialRenderHandle() = default;

	static FMaterialRenderHandle FromRenderProxy(const FMaterialRenderProxy* InRenderProxy)
	{
		FMaterialRenderHandle Handle;
		Handle.RenderProxy = InRenderProxy;
		return Handle;
	}

	bool IsValid() const { return RenderProxy != nullptr; }

	const FMaterialRenderProxy* ResolveRenderProxy() const { return RenderProxy; }

	bool operator==(const FMaterialRenderHandle&) const = default;

private:
	const FMaterialRenderProxy* RenderProxy = nullptr;
};
