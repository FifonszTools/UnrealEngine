// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/Font.h"
#include "Engine/FontFace.h"
#include "Engine/IFontHost.h"
#include "Engine/Texture2D.h"
#include "Fonts/LegacyFontInfoCache.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace UE::RenderAssets::Tests
{

namespace
{
	/** Saves Source with tagged properties and loads the result into Target, as an uncooked package would. */
	void SaveAndLoad(UObject& Source, UObject& Target)
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		FObjectAndNameAsStringProxyArchive SaveArchive(Writer, /*bInLoadIfFindFails*/ false);
		Source.Serialize(SaveArchive);

		FMemoryReader Reader(Bytes);
		FObjectAndNameAsStringProxyArchive LoadArchive(Reader, /*bInLoadIfFindFails*/ false);
		LoadArchive.SetCustomVersions(SaveArchive.GetCustomVersions());
		Target.Serialize(LoadArchive);
	}

	/** Allows distance field fonts, as a project with UUserInterfaceSettings::bEnableDistanceFieldFontRasterization does. */
	class FDistanceFieldFontHost final : public IFontHost
	{
	public:
		virtual TSharedPtr<FFontCache> GetRuntimeFontCache() override { return nullptr; }
		virtual TSharedPtr<FFontCache> GetRendererFontCache() override { return nullptr; }
		virtual bool IsDistanceFieldFontRasterizationEnabled() override { return true; }
#if WITH_EDITOR
		virtual void FlushRendererFontCache(const TCHAR*) override {}
		virtual FString MakeSourceFileTagValue(const FString& SourceFilename) override { return SourceFilename; }
#endif // WITH_EDITOR
	};
}

// The font types live in RenderAssets but keep the /Script/Engine paths that saved assets and configs name.
TEST_CASE("RenderAssets::Font::TypesKeepEnginePath", "[RenderAssets][Font]")
{
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/Engine.Font")) == UFont::StaticClass());
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/Engine.FontFace")) == UFontFace::StaticClass());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.FontCharacter")) == FFontCharacter::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.FontImportOptionsData")) == FFontImportOptionsData::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.FontFacePlatformRasterizationOverrides")) == FFontFacePlatformRasterizationOverrides::StaticStruct());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/Engine.EFontCacheType")) == StaticEnum<EFontCacheType>());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/Engine.ERuntimeFontSource")) == StaticEnum<ERuntimeFontSource>());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/Engine.EFontImportCharacterSet")) == StaticEnum<EFontImportCharacterSet>());

	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/RenderAssets.Font")) == nullptr);
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/RenderAssets.FontFace")) == nullptr);
}

// An offline cached font measures text from its baked characters, and its characters and remap table survive a save and load.
TEST_CASE("RenderAssets::Font::OfflineFont", "[RenderAssets][Font]")
{
	TStrongObjectPtr<UTexture2D> Page(NewObject<UTexture2D>(GetTransientPackage(), TEXT("FontTestsPage"), RF_Transient));
	TStrongObjectPtr<UFont> Font(NewObject<UFont>(GetTransientPackage(), TEXT("FontTestsOfflineFont"), RF_Transient));
	REQUIRE(Page);
	REQUIRE(Font);

	Font->FontCacheType = EFontCacheType::Offline;
	Font->Textures.Add(Page.Get());
	Font->Kerning = 1;
	Font->IsRemapped = 1;
	// Character 0 is narrow and short, character 1 is wide and tall; 'A' and 'B' map to them.
	FFontCharacter& Narrow = Font->Characters.AddDefaulted_GetRef();
	Narrow.USize = 4;
	Narrow.VSize = 6;
	FFontCharacter& Wide = Font->Characters.AddDefaulted_GetRef();
	Wide.StartU = 4;
	Wide.USize = 10;
	Wide.VSize = 12;
	Font->CharRemap.Add(TEXT('A'), 0);
	Font->CharRemap.Add(TEXT('B'), 1);
	Font->CacheCharacterCountAndMaxCharHeight();

	CHECK(Font->RemapChar(TEXT('B')) == TCHAR(1));
	CHECK(Font->RemapChar(TEXT('Z')) == UFont::NULLCHARACTER);

	float Width = 0.0f;
	float Height = 0.0f;
	Font->GetCharSize(TEXT('A'), Width, Height);
	CHECK(Width == 4.0f);
	// Every character is as tall as the tallest one, so text does not shift vertically.
	CHECK(Height == 12.0f);
	CHECK(Font->GetMaxCharHeight() == 12.0f);

	int32 StringHeight = 0;
	int32 StringWidth = 0;
	Font->GetStringHeightAndWidth(TEXT("AB"), StringHeight, StringWidth);
	CHECK(StringWidth == 4 + 10 + 1);
	CHECK(StringHeight == 12);
	CHECK(Font->GetStringSize(TEXT("ABA")) == 4 + 10 + 4 + 2);

	// FFontCharacter has a native serializer.
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		FFontCharacter Saved = Wide;
		Writer << Saved;
		FFontCharacter Loaded;
		FMemoryReader Reader(Bytes);
		Reader << Loaded;
		CHECK(Loaded.StartU == 4);
		CHECK(Loaded.USize == 10);
		CHECK(Loaded.VSize == 12);
	}

	TStrongObjectPtr<UFont> Loaded(NewObject<UFont>(GetTransientPackage(), TEXT("FontTestsLoadedOfflineFont"), RF_Transient));
	SaveAndLoad(*Font, *Loaded);
	Loaded->CacheCharacterCountAndMaxCharHeight();
	REQUIRE(Loaded->Characters.Num() == 2);
	CHECK(Loaded->Textures.Num() == 1);
	CHECK(Loaded->Textures[0] == Page.Get());
	CHECK(Loaded->CharRemap.FindRef(TEXT('B')) == 1);
	CHECK(Loaded->GetStringSize(TEXT("AB")) == 4 + 10 + 1);
}

// Without Engine a runtime font has no font cache to measure with, finds its composite font, and can be destroyed.
TEST_CASE("RenderAssets::Font::RuntimeFontWithoutEngine", "[RenderAssets][Font]")
{
	TStrongObjectPtr<UFont> Font(NewObject<UFont>(GetTransientPackage(), TEXT("FontTestsRuntimeFont"), RF_Transient));
	REQUIRE(Font);
	Font->FontCacheType = EFontCacheType::Runtime;
	Font->LegacyFontSize = 14;
	Font->LegacyFontName = TEXT("Bold");

	const FSlateFontInfo FontInfo = Font->GetLegacySlateFontInfo();
	CHECK(FontInfo.FontObject == Font.Get());
	CHECK(FontInfo.Size == 14.0f);
	CHECK(FontInfo.TypefaceFontName == FName(TEXT("Bold")));

	CHECK(Font->GetCompositeFont() == &Font->GetInternalCompositeFont());
	Font->RuntimeFontSource = ERuntimeFontSource::CoreStyleDefault;
	CHECK(Font->GetCompositeFont() == &FLegacyFontInfoCache::Get().GetDefaultFont().Get());
	CHECK(!Font->GetCompositeFont()->DefaultTypeface.Fonts.IsEmpty());

	float Width = -1.0f;
	float Height = -1.0f;
	Font->GetCharSize(TEXT('A'), Width, Height);
	CHECK(Width == 0.0f);
	CHECK(Height == 0.0f);
	CHECK(Font->GetCharKerning(TEXT('A'), TEXT('V')) == 0);
	CHECK(Font->GetMaxCharHeight() == 0.0f);
	CHECK(Font->GetStringSize(TEXT("Text")) == 0);

	Font->FontCacheType = EFontCacheType::Offline;
	CHECK(Font->GetCompositeFont() == nullptr);

	// Flushing the renderer's font cache is skipped when there is none.
	UFont* Destroyed = NewObject<UFont>(GetTransientPackage(), TEXT("FontTestsDestroyedFont"), RF_Transient);
	Destroyed->FontCacheType = EFontCacheType::Runtime;
	const TWeakObjectPtr<UFont> WeakDestroyed(Destroyed);
	Destroyed->MarkAsGarbage();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	CHECK(!WeakDestroyed.IsValid());
}

// A font face keeps inline font data through a save and load, and takes its distance field mode from the host and the device settings.
TEST_CASE("RenderAssets::Font::FontFace", "[RenderAssets][Font]")
{
	TStrongObjectPtr<UFontFace> Face(NewObject<UFontFace>(GetTransientPackage(), TEXT("FontTestsFace"), RF_Transient));
	REQUIRE(Face);
	Face->LoadingPolicy = EFontLoadingPolicy::Inline;
	Face->Hinting = EFontHinting::AutoLight;
	Face->FontFaceData->SetData(TArray<uint8>({ 1, 2, 3, 4 }));

	TStrongObjectPtr<UFontFace> Loaded(NewObject<UFontFace>(GetTransientPackage(), TEXT("FontTestsLoadedFace"), RF_Transient));
	SaveAndLoad(*Face, *Loaded);
	CHECK(Loaded->GetHinting() == EFontHinting::AutoLight);
	CHECK(Loaded->GetLoadingPolicy() == EFontLoadingPolicy::Inline);
	CHECK(Loaded->GetFontFaceData()->GetData() == TArray<uint8>({ 1, 2, 3, 4 }));

	IConsoleVariable* ModeVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("UI.SlateSDFText.RasterizationMode"));
	REQUIRE(ModeVariable);
	const FString OldMode = ModeVariable->GetString();
	ModeVariable->Set(TEXT("Msdf"), ECVF_SetByCode);

	Face->bEnableDistanceFieldRendering = true;

	SECTION("Without Engine there are only bitmap fonts")
	{
		Face->PostLoad();
		CHECK(Face->GetRasterizationSettings().Mode == EFontRasterizationMode::Bitmap);
	}

	SECTION("A host that allows distance field fonts gives the device mode and resolution")
	{
		FDistanceFieldFontHost Host;
		SetFontHost(&Host);
		ON_SCOPE_EXIT { SetFontHost(nullptr); };

		Face->PostLoad();
		CHECK(Face->GetRasterizationSettings().Mode == EFontRasterizationMode::Msdf);
		CHECK(Face->GetRasterizationSettings().DistanceFieldPpem == Face->MidMultiDistanceFieldPpem);

		// A platform override replaces the device mode, and the resolution follows the new mode.
		FFontFacePlatformRasterizationOverrides Overrides;
		Overrides.MsdfOverride = EFontRasterizationMode::Sdf;
		Face->PlatformRasterizationModeOverrides = Overrides;
		Face->PostLoad();
		CHECK(Face->GetRasterizationSettings().Mode == EFontRasterizationMode::Sdf);
		CHECK(Face->GetRasterizationSettings().DistanceFieldPpem == Face->MidDistanceFieldPpem);

		// A face that does not opt in stays bitmap.
		Face->bEnableDistanceFieldRendering = false;
		Face->PostLoad();
		CHECK(Face->GetRasterizationSettings().Mode == EFontRasterizationMode::Bitmap);
	}

	ModeVariable->Set(*OldMode, ECVF_SetByCode);
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
