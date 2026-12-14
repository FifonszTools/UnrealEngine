// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/TextureLODSettingsForTexture.h"
#include "Engine/Texture.h"
#include "Engine/TextureLODSettings.h"
#include "TextureHostPrivate.h"

namespace UE::TextureLODSettings
{

int32 CalculateLODBias(const UTextureLODSettings& Settings, const UTexture* Texture, bool bIncCinematicMips)
{
	check( Texture );
	TextureMipGenSettings MipGenSetting = TMGS_MAX;
	int32 TextureMinSize = 0;
	int32 TextureMaxSize = 0;

#if WITH_EDITORONLY_DATA
	MipGenSetting = GTextureBuildHost->GetMipGenSettings(*Texture);
#endif
#if WITH_EDITOR
	TextureMinSize = Texture->GetMinTextureSize();
	TextureMaxSize = Texture->GetMaxTextureSize();
#endif // #if WITH_EDITOR

	// note: these are the Platform texture size and can return 0 during build!
	float Width = Texture->GetSurfaceWidth();
	float Height = Texture->GetSurfaceHeight();

	return Settings.CalculateLODBias( FMath::RoundToInt(Width), FMath::RoundToInt(Height), TextureMinSize, TextureMaxSize, Texture->LODGroup, Texture->LODBias, bIncCinematicMips ? Texture->NumCinematicMipLevels : 0, MipGenSetting, Texture->IsCurrentlyVirtualTextured(), Texture->IsStreamable());
}

ETextureSamplerFilter GetSamplerFilter(const UTextureLODSettings& Settings, const UTexture* Texture)
{
	// Default to point filtering.
	ETextureSamplerFilter Filter = ETextureSamplerFilter::Point;

	switch(Texture->Filter)
	{
		case TF_Nearest:
			Filter = ETextureSamplerFilter::Point;
			break;
		case TF_Bilinear:
			Filter = ETextureSamplerFilter::Bilinear;
			break;
		case TF_Trilinear:
			Filter = ETextureSamplerFilter::Trilinear;
			break;

		// TF_Default
		default:
			// Use LOD group value to find proper filter setting.
			Filter = Settings.TextureLODGroups[Texture->LODGroup].Filter;
	}

	return Filter;
}

ETextureMipLoadOptions GetMipLoadOptions(const UTextureLODSettings& Settings, const UTexture* Texture)
{
	check(Texture);
	if (Texture->MipLoadOptions != ETextureMipLoadOptions::Default)
	{
		return Texture->MipLoadOptions;
	}
	else
	{
		return Settings.TextureLODGroups[Texture->LODGroup].MipLoadOptions;
	}
}

} // namespace UE::TextureLODSettings
