// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Misc/ConfigCacheIni.h"
#include "Interfaces/ITargetPlatform.h"
#include "Common/TargetPlatformSettingsBase.h"
#include "Common/TargetPlatformBase.h"
#include "WasmPlatformProperties.h"

#if WITH_ENGINE
#include "StaticMeshLODGroup.h"
#include "StaticMeshResources.h"
#endif // WITH_ENGINE

class UTextureLODSettings;

/**
 * Implements the Wasm target platform.
 */
class FWasmTargetPlatformSettings : public TTargetPlatformSettingsBase<FWasmPlatformProperties>
{
public:

	/**
	 * Default constructor.
	 */
	FWasmTargetPlatformSettings( );

	//~ Begin ITargetPlatform Interface

	virtual bool SupportsFeature( ETargetPlatformFeatures Feature ) const override
	{
		switch (Feature)
		{
		case ETargetPlatformFeatures::Packaging:
			return true;
		case ETargetPlatformFeatures::MobileRendering:
			return true;
		case ETargetPlatformFeatures::DeferredRendering:
			return false;
		case ETargetPlatformFeatures::HalfFloatVertexFormat:
			return false;
		}

		return TTargetPlatformSettingsBase<FWasmPlatformProperties>::SupportsFeature(Feature);
	}


	virtual void GetAllPossibleShaderFormats( TArray<FName>& OutFormats ) const override;

	virtual void GetAllTargetedShaderFormats( TArray<FName>& OutFormats ) const override;

	// Mobile forward reads the encoded captures, mobile deferred and clustered reflections the full ones (as 5.9)
	virtual void GetReflectionCaptureFormats( TArray<FName>& OutFormats ) const override
	{
		OutFormats.Add(FName(TEXT("EncodedHDR")));
		OutFormats.Add(FName(TEXT("FullHDR")));
	}

#if WITH_ENGINE
	virtual const class FStaticMeshLODSettings& GetStaticMeshLODSettings() const override;

	virtual const UTextureLODSettings& GetTextureLODSettings() const override;

	virtual void RegisterTextureLODSettings(const UTextureLODSettings* InTextureLODSettings) override
	{
		TextureLODSettings = InTextureLODSettings;
	}

#endif // WITH_ENGINE

	//~ End ITargetPlatform Interface

private:


#if WITH_ENGINE
	// Holds the cached target LOD settings.
	const UTextureLODSettings* TextureLODSettings;

	// Holds the static mesh LOD settings.
	FStaticMeshLODSettings StaticMeshLODSettings;
#endif

};
