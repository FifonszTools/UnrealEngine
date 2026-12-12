// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SparseVolumeTexture/ISparseVolumeTextureHost.h"

#include "SparseVolumeTexture/SparseVolumeTexture.h"

#if WITH_EDITORONLY_DATA
#include "EditorFramework/AssetImportData.h"
#include "SparseVolumeTexture/SparseVolumeTextureImportData.h"
#include "UObject/AssetRegistryTagsContext.h"
#endif

#if WITH_EDITOR
#include "Editor/EditorEngineDelegates.h"
#include "Editor/IEditorEngineProvider.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialUpdateContext.h"
#include "MaterialShared.h"
#include "UObject/UObjectIterator.h"
#endif

static struct FEngineSparseVolumeTextureHost final : UE::SVT::ISparseVolumeTextureHost
{
	FEngineSparseVolumeTextureHost()
	{
		UE::SVT::SetSparseVolumeTextureHost(this);
	}

	~FEngineSparseVolumeTextureHost()
	{
		UE::SVT::SetSparseVolumeTextureHost(nullptr);
	}

#if WITH_EDITORONLY_DATA
	virtual void GetAssetRegistryTags(const UStreamableSparseVolumeTexture& Texture, FAssetRegistryTagsContext Context) override
	{
		if (const UAssetImportData* AssetImportData = Texture.GetPartial<FSparseVolumeTextureImportData>().AssetImportData)
		{
			Context.AddTag(UObject::FAssetRegistryTag(UObject::SourceFileTagName(), AssetImportData->GetSourceData().ToJson(), UObject::FAssetRegistryTag::TT_Hidden));
		}
	}
#endif

#if WITH_EDITOR
	virtual void NotifyMaterials(USparseVolumeTexture& Texture, bool bInvalidatesShaders) override
	{
		// Create a material update context to safely update materials.
		FMaterialUpdateContext UpdateContext;

		// Notify any material that uses this texture
		TSet<UMaterial*> BaseMaterialsThatUseThisTexture;
		for (TObjectIterator<UMaterialInterface> It; It; ++It)
		{
			UMaterialInterface* MaterialInterface = *It;
			if (!FPlatformProperties::IsServerOnly() && (MaterialInterface->ContainsDefaultTexture(&Texture)))
			{
				UpdateContext.AddMaterialInterface(MaterialInterface);
				// This is a bit tricky. We want to make sure all materials using this texture are
				// updated. Materials are always updated. Material instances may also have to be
				// updated and if they have static permutations their children must be updated
				// whether they use the texture or not! The safe thing to do is to add the instance's
				// base material to the update context causing all materials in the tree to update.
				BaseMaterialsThatUseThisTexture.Add(MaterialInterface->GetMaterial());
			}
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

	virtual bool IsEditorEnginePresent() override
	{
		IEditorEngineProvider* EditorEngineProvider = GetEditorEngineProvider();
		return EditorEngineProvider && EditorEngineProvider->IsEditorEnginePresent();
	}

	virtual void RegisterEditorDelegates(UStreamableSparseVolumeTexture& Texture) override
	{
		UE::Editor::Assets::OnAddExtraObjectsToDelete.AddUObject(&Texture, &UStreamableSparseVolumeTexture::OnAddExtraObjectsToDelete);
	}

	virtual void UnregisterEditorDelegates(UStreamableSparseVolumeTexture& Texture) override
	{
		UE::Editor::Assets::OnAddExtraObjectsToDelete.RemoveAll(&Texture);
	}
#endif
} GEngineSparseVolumeTextureHost;
