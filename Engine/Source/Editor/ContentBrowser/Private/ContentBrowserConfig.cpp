// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ContentBrowserConfig.h"

#include "ContentBrowserLog.h"
#include "Misc/AssetAccessRestrictions.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ContentBrowserConfig)

TObjectPtr<UContentBrowserConfig> UContentBrowserConfig::Instance = nullptr;

bool FContentBrowserInstanceConfig::IsShowingAssetAccessSpecifierIcon(EAssetAccessSpecifier InAssetAccessSpecifier) const
{
	switch (InAssetAccessSpecifier)
	{
		case EAssetAccessSpecifier::Public:
			return bShowPublicAssetAccessSpecifierIcon;
		case EAssetAccessSpecifier::EpicInternal:
			return bShowEpicInternalAssetAccessSpecifierIcon;
		case EAssetAccessSpecifier::Private:
			return bShowPrivateAssetAccessSpecifierIcon;
		default:
		{
			ensureMsgf(false, TEXT("Unrecognized EAssetAccessSpecifier value '%d'"), EnumToUnderlyingType(InAssetAccessSpecifier));
			return false;
		}
	}
}

void FContentBrowserInstanceConfig::SetShowAssetAccessSpecifierIcon(EAssetAccessSpecifier InAssetAccessSpecifier, bool bInShowIcon)
{
	switch (InAssetAccessSpecifier)
	{
		case EAssetAccessSpecifier::Public:
			bShowPublicAssetAccessSpecifierIcon = bInShowIcon;
			break;
		case EAssetAccessSpecifier::EpicInternal:
			bShowEpicInternalAssetAccessSpecifierIcon = bInShowIcon;
			break;
		case EAssetAccessSpecifier::Private:
			bShowPrivateAssetAccessSpecifierIcon = bInShowIcon;
			break;
		default:
		{
			ensureMsgf(false, TEXT("Unrecognized EAssetAccessSpecifier value '%d'"), EnumToUnderlyingType(InAssetAccessSpecifier));
			break;
		}
	}
}

UContentBrowserFavoriteProjectSettings* UContentBrowserFavoriteProjectSettings::Get()
{
	return GetMutableDefault<UContentBrowserFavoriteProjectSettings>();
}

void UContentBrowserConfig::Initialize()
{
	if (!Instance)
	{
		Instance = NewObject<UContentBrowserConfig>(); 
		Instance->AddToRoot();
	}
}
