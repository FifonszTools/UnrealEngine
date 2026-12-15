// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/ITextureHost.h"

#include "ContentStreaming.h"
#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureLODSettings.h"
#include "Engine/VolumeTexture.h"
#include "EngineModule.h"
#include "Materials/MaterialUpdateContext.h"
#include "RendererInterface.h"
#include "RenderingThread.h"
#include "Streaming/TextureStreamingHelpers.h"
#include "TextureResource.h"

#if WITH_EDITORONLY_DATA
#include "EditorFramework/AssetImportData.h"
#include "TextureImportData.h"
#include "UObject/AssetRegistryTagsContext.h"
#endif

#if WITH_EDITOR
#include "AssetCompilingManager.h"
#include "AsyncCompilationHelpers.h"
#include "Engine/Engine.h"
#include "Engine/RendererSettings.h"
#include "ImageUtils.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "ObjectCacheContext.h"
#include "ObjectCacheEventSink.h"
#include "TextureCompiler.h"
#include "UObject/StrongObjectPtr.h"
#endif

// This is used to prevent the PostEditChange to automatically update the material dependencies & material context, in some case we want to manually control this
// to be more efficient.
ENGINE_API bool GDisableAutomaticTextureMaterialUpdateDependencies = false;

static struct FEngineTextureHost final : ITextureHost
{
	FEngineTextureHost()
	{
		UTexture::SetHost(this);
	}

	virtual const UTextureLODSettings* GetActiveLODSettings() override
	{
		return UTextureLODSettings::GetActive();
	}

	virtual bool IsStreamingEnabled() override
	{
		return IStreamingManager::Get().IsRenderAssetStreamingEnabled(EStreamableRenderAssetType::Texture);
	}

	virtual void ForceUpdateStreaming() override
	{
		if (!IStreamingManager::HasShutdown())
		{
#if 0
// For test purposes only.
			static int32 MipCount = 14;
			MipCount--;
			if (MipCount < 9)
			{
				MipCount = 14;
			}
			UTexture2D::SetMinTextureResidentMipCount(MipCount);
#endif

			// Make sure we iterate over all textures by setting it to high value.
			IStreamingManager::Get().SetNumIterationsForNextFrame( 100 );
			// Update resource streaming with updated texture LOD bias/ max texture mip count.
			IStreamingManager::Get().UpdateResourceStreaming( 0 );
			// Block till requests are finished.
			IStreamingManager::Get().BlockTillAllRequestsFinished();
		}
	}

	virtual void OnLoaded(UTexture& Texture) override
	{
#if UE_WITH_TEXTURE_USAGE_CSV_STATS
		if (UE::TextureUsageCsvStats::IsEnabled())
		{
			UE::TextureUsageCsvStats::OnTextureLoaded(&Texture);
		}
#endif
	}

	virtual void OnDestroyed(UTexture& Texture) override
	{
#if UE_WITH_TEXTURE_USAGE_CSV_STATS
		if (UE::TextureUsageCsvStats::IsEnabled())
		{
			UE::TextureUsageCsvStats::OnTextureDestroyed(&Texture);
		}
#endif
	}

	virtual FTextureResource* CreateVirtualTexture2DResource(const UTexture2D& Texture) override
	{
		return new FVirtualTexture2DResource(&Texture, Texture.GetPlatformData()->VTData, Texture.GetCachedLODBias());
	}

	virtual void GetVirtualTextureInfo(const FVirtualTexture2DResource& Resource, uint32& OutTileSize, uint32& OutNumMips) override
	{
		OutTileSize = Resource.GetTileSize();
		OutNumMips = Resource.GetNumMips();
	}

	virtual void LockVirtualTextureTiles(FVirtualTexture2DResource& Resource, int32 NumMips) override
	{
		ENQUEUE_RENDER_COMMAND(RequestVTTiles)([Resource = &Resource, NumMips](FRHICommandListImmediate&)
		{
			GetRendererModule().LockVirtualTextureTiles(Resource->GetProducerHandle(), Resource->GetNumMips() - NumMips);
		});
	}

#if WITH_EDITORONLY_DATA
	virtual void GetAssetRegistryTags(const UTexture& Texture, FAssetRegistryTagsContext Context) override
	{
		if (const UAssetImportData* AssetImportData = Texture.GetPartial<FTextureImportData>().AssetImportData)
		{
			Context.AddTag(UObject::FAssetRegistryTag(UObject::SourceFileTagName(), AssetImportData->GetSourceData().ToJson(), UObject::FAssetRegistryTag::TT_Hidden));
		}
	}
#endif

#if WITH_EDITOR
	virtual bool IsAsyncCompilationAllowed(UTexture& Texture) override
	{
		return FTextureCompilingManager::Get().IsAsyncCompilationAllowed(&Texture);
	}

	virtual void AddToCompilation(UTexture& Texture) override
	{
		FTextureCompilingManager::Get().AddTextures({ &Texture });
	}

	virtual void FinishCompilation(TArrayView<UTexture* const> Textures) override
	{
		FTextureCompilingManager::Get().FinishCompilation(Textures);
	}

	virtual void ForceDeferredRebuildAnyThread(const TWeakObjectPtr<UTexture>& Texture) override
	{
		FTextureCompilingManager::Get().ForceDeferredTextureRebuildAnyThread({ Texture });
	}

	virtual void SaveStallStack(uint64 Cycles) override
	{
		AsyncCompilationHelpers::SaveStallStack(Cycles);
	}

	virtual UTexture2D* GetDefaultTexture2D(const UTexture2D& Texture) override
	{
		static TStrongObjectPtr<UTexture2D> CheckerboardTexture;
		static TStrongObjectPtr<UTexture2D> WhiteTexture;
		static TStrongObjectPtr<UTexture2D> NormalMapTexture;
		static TStrongObjectPtr<UTexture2D> EmptyTexture;

		if (!NormalMapTexture.IsValid())
		{
			NormalMapTexture.Reset(FImageUtils::CreateCheckerboardTexture(FColor(128, 128, 255), FColor(128, 128, 255)));
		}

		if (!EmptyTexture.IsValid())
		{
			EmptyTexture.Reset(FImageUtils::CreateCheckerboardTexture(FColor(0, 0, 0, 0), FColor(0, 0, 0, 0)));
		}

		if (!CheckerboardTexture.IsValid())
		{
			CheckerboardTexture.Reset(FImageUtils::CreateCheckerboardTexture(FColor(200, 200, 200, 128), FColor(128, 128, 128, 128)));
		}

		if (!WhiteTexture.IsValid())
		{
			WhiteTexture.Reset(FImageUtils::CreateCheckerboardTexture(FColor(255, 255, 255), FColor(255, 255, 255)));
		}

		// Normal maps requires a special default value
		if (Texture.IsNormalMap())
		{
			return NormalMapTexture.Get();
		}

		// Disable masks and displacement effects until they are compiled
		// otherwise could cause major visual artefacts.
		if (Texture.LODGroup == TEXTUREGROUP_Terrain_Heightmap ||
			Texture.LODGroup == TEXTUREGROUP_Terrain_Weightmap ||
			Texture.CompressionSettings == TC_Masks ||
			Texture.CompressionSettings == TC_Displacementmap ||
			Texture.CompressionSettings == TC_VectorDisplacementmap)
		{
			return EmptyTexture.Get();
		}

		if (Texture.LODGroup == TEXTUREGROUP_Lightmap ||
			Texture.LODGroup == TEXTUREGROUP_Shadowmap ||
			Texture.LODGroup == TEXTUREGROUP_ColorLookupTable)
		{
			return WhiteTexture.Get();
		}

		// Anything that is not a basecolor will be effectively
		// removed during the compilation phase to reduce visual
		// artefacts to a minimum.
		if (Texture.SRGB == false ||
			Texture.CompressionSettings != TC_Default)
		{
			return EmptyTexture.Get();
		}

		return CheckerboardTexture.Get();
	}

	virtual UVolumeTexture* GetDefaultVolumeTexture(const UVolumeTexture& Texture) override
	{
		static TStrongObjectPtr<UVolumeTexture> CheckerboardTexture;
		if (!CheckerboardTexture.IsValid())
		{
			CheckerboardTexture.Reset(FImageUtils::CreateCheckerboardVolumeTexture(FColor(200, 200, 200, 128), FColor(128, 128, 128, 128)));
		}
		return CheckerboardTexture.Get();
	}

	virtual void MarkCompilationAsCanceled(UTexture& Texture) override
	{
		FAssetCompilingManager::Get().MarkCompilationAsCanceled({ &Texture });
	}

	virtual TArray<UTexture*> GetTexturesAffectedByTexture(UTexture& Texture) override
	{
		FObjectCacheContextScope ObjectCache;
		TArray<UTexture*> Textures;
		for (UTexture* AffectedTexture : ObjectCache.GetContext().GetTexturesAffectedByTexture(&Texture))
		{
			Textures.Add(AffectedTexture);
		}
		return Textures;
	}

	virtual void NotifyCompositeTextureChanged(UTexture& Texture) override
	{
		FObjectCacheEventSink::NotifyCompositeTextureChanged_Concurrent(&Texture);
	}

	virtual void UpdateDependentMaterials(UTexture& Texture) override
	{
		if (GDisableAutomaticTextureMaterialUpdateDependencies)
		{
			return;
		}

		FObjectCacheContextScope ObjectCache;
		TArray<UMaterial*> MaterialsToUpdate;
		TSet<UMaterial*> BaseMaterialsThatUseThisTexture;
		for (UMaterialInterface* MaterialInterface : ObjectCache.GetContext().GetMaterialsAffectedByTexture(&Texture))
		{
			UMaterial* Material = MaterialInterface->GetMaterial();
			bool MaterialAlreadyCompute = false;
			BaseMaterialsThatUseThisTexture.Add(Material, &MaterialAlreadyCompute);
			if (!MaterialAlreadyCompute)
			{
				FMaterialBuildData& BuildData = Material->GetPartial<FMaterialBuildData>();
				if (BuildData.NeedsRecompileForTextureEdit(&Texture))
				{
					MaterialsToUpdate.Add(Material);
					BuildData.UpdateMaterialShaderCacheAndTextureReferences();
				}
			}
		}

		if (MaterialsToUpdate.Num())
		{
			FMaterialUpdateContext UpdateContext;

			for (UMaterial* MaterialToUpdate: MaterialsToUpdate)
			{
				UpdateContext.AddMaterial(MaterialToUpdate);
			}
		}
	}

	virtual void NotifyMaterials(UTexture& Texture, bool bInvalidatesShaders) override
	{
		// Create a material update context to safely update materials.
		{
			FMaterialUpdateContext UpdateContext;

			// Notify any material that uses this texture
			FObjectCacheContextScope ObjectCache;
			TSet<UMaterial*> BaseMaterialsThatUseThisTexture;
			for (UMaterialInterface* MaterialInterface : ObjectCache.GetContext().GetMaterialsAffectedByTexture(&Texture))
			{
				UpdateContext.AddMaterialInterface(MaterialInterface);
				// This is a bit tricky. We want to make sure all materials using this texture are
				// updated. Materials are always updated. Material instances may also have to be
				// updated and if they have static permutations their children must be updated
				// whether they use the texture or not! The safe thing to do is to add the instance's
				// base material to the update context causing all materials in the tree to update.
				BaseMaterialsThatUseThisTexture.Add(MaterialInterface->GetMaterial());
			}

			// Go ahead and update any base materials that need to be.
			if (bInvalidatesShaders)
			{
				for (TSet<UMaterial*>::TConstIterator It(BaseMaterialsThatUseThisTexture); It; ++It)
				{
					(*It)->PostEditChange();
				}
			}
			else
			{
				FPropertyChangedEvent EmptyPropertyUpdateStruct(nullptr);
				for (TSet<UMaterial*>::TConstIterator It(BaseMaterialsThatUseThisTexture); It; ++It)
				{
					(*It)->GetPartial<FMaterialBuildEngineData>().PostEditChangePropertyInternal(EmptyPropertyUpdateStruct, FMaterialBuildEngineData::EPostEditChangeEffectOnShaders::DoesNotInvalidate);
				}
			}
		}
	}

	virtual FVector2D GetWhiteChromaticityCoordinate() override
	{
		return GetDefault<URendererSettings>()->WhiteChromaticityCoordinate;
	}

	virtual bool IsAutosaving() override
	{
		return GEngine && GEngine->IsAutosaving();
	}
#endif
} GEngineTextureHost;
