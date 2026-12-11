// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/IFontHost.h"
#include "Engine/UserInterfaceSettings.h"
#include "EngineFontServices.h"
#include "Fonts/FontCache.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/SlateRenderer.h"

#if WITH_EDITOR
#include "EditorFramework/AssetImportData.h"
#endif // WITH_EDITOR

namespace UE::Engine::Private
{

/** Gives UFont and UFontFace in RenderAssets Engine's font cache, the Slate renderer's font cache and the user interface settings. */
static class FEngineFontHost final : public UE::RenderAssets::IFontHost
{
public:
	FEngineFontHost()
	{
		UE::RenderAssets::SetFontHost(this);
	}

	// RenderAssets can outlive Engine, so it falls back to its default host when Engine unloads
	~FEngineFontHost()
	{
		UE::RenderAssets::SetFontHost(nullptr);
	}

	virtual TSharedPtr<FFontCache> GetRuntimeFontCache() override
	{
		// Engine font services are never created on a dedicated server, so runtime fonts have no cache to measure with there
		return FEngineFontServices::IsInitialized() ? FEngineFontServices::Get().GetFontCache() : nullptr;
	}

	virtual TSharedPtr<FFontCache> GetRendererFontCache() override
	{
		if (FSlateApplication::IsInitialized())
		{
			if (FSlateRenderer* SlateRenderer = FSlateApplication::Get().GetRenderer())
			{
				return SlateRenderer->GetFontCache();
			}
		}
		return nullptr;
	}

	virtual bool IsDistanceFieldFontRasterizationEnabled() override
	{
		return GetDefault<UUserInterfaceSettings>()->bEnableDistanceFieldFontRasterization;
	}

#if WITH_EDITOR
	virtual void FlushRendererFontCache(const TCHAR* Reason) override
	{
		if (FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().GetRenderer()->FlushFontCache(Reason);
		}
	}

	virtual FString MakeSourceFileTagValue(const FString& SourceFilename) override
	{
		FAssetImportInfo ImportInfo;
		ImportInfo.Insert(FAssetImportInfo::FSourceFile(SourceFilename));
		return ImportInfo.ToJson();
	}
#endif // WITH_EDITOR
} GEngineFontHost;

} // namespace UE::Engine::Private
