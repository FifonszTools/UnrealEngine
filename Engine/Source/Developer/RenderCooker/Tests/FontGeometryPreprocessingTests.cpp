// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Builds the sub-face list and the preprocessed glyph geometry of a font face, in and out of AutoRTFM transactions, through
// the font build host RenderCooker registers, and reads the geometry back as FontCore does.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "Fonts/FontGeometryPreprocessing.h"

#if WITH_EDITOR && WITH_FREETYPE

#include "AutoRTFM.h"
#include "Engine/FontFace.h"
#include "Engine/IFontHost.h"
#include "Fonts/CompositeFont.h"
#include "Fonts/FontCache.h"
#include "Fonts/FontTypes.h"
#include "Fonts/PreprocessedFontGeometry.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::FontBuild::Tests
{

static TArray<uint8> LoadRoboto()
{
	TArray<uint8> FontFile;
	const FString Filename = FPaths::EngineContentDir() / TEXT("Slate/Fonts/Roboto-Regular.ttf");
	INFO("Font file: " << TCHAR_TO_UTF8(*Filename));
	REQUIRE(FFileHelper::LoadFileToArray(FontFile, *Filename));
	return FontFile;
}

/** A font atlas that keeps its pixels on the CPU; the font face build never draws into it. */
class FCpuFontAtlas final : public FFontAtlas
{
public:
	using FFontAtlas::FFontAtlas;

	virtual FSlateShaderResource* GetSlateTexture() const override { return nullptr; }
	virtual FTextureResource* GetEngineTexture() override { return nullptr; }
	virtual void ConditionalUpdateTexture() override {}
	virtual void ReleaseResources() override {}
};

class FCpuFontAtlasFactory final : public IFontAtlasFactory
{
public:
	virtual FIntPoint GetAtlasSize(EFontAtlasContentType) const override
	{
		return FIntPoint(256, 256);
	}

	virtual TSharedRef<FFontAtlas> CreateFontAtlas(EFontAtlasContentType InContentType) const override
	{
		return MakeShared<FCpuFontAtlas>(256, 256, InContentType, ETextureAtlasPaddingStyle::DilateBorder);
	}

	virtual TSharedPtr<IFontTexture> CreateNonAtlasedTexture(const uint32, const uint32, EFontAtlasContentType, const TArray<uint8>&) const override
	{
		return nullptr;
	}
};

/** The font host of an editor: it has a UI renderer font cache and allows distance field fonts. */
class FEditorFontHost final : public UE::RenderAssets::IFontHost
{
public:
	virtual TSharedPtr<FFontCache> GetRuntimeFontCache() override { return nullptr; }
	virtual TSharedPtr<FFontCache> GetRendererFontCache() override { return RendererFontCache; }
	virtual bool IsDistanceFieldFontRasterizationEnabled() override { return true; }
	virtual void FlushRendererFontCache(const TCHAR*) override {}
	virtual FString MakeSourceFileTagValue(const FString&) override { return FString(); }

private:
	TSharedPtr<FFontCache> RendererFontCache = MakeShared<FFontCache>(MakeShared<FCpuFontAtlasFactory>(), ETextureAtlasThreadId::Game);
};

TEST_CASE("RenderCooker::Font geometry preprocessing lists the sub-faces and builds the geometry once", "[RenderCooker][Fonts]")
{
	SECTION("A null FreeType face, as from a sub-face that FreeType failed to open, builds nothing")
	{
		FontCore::FPreprocessedFontGeometry Geometry;
		CHECK_FALSE(PreprocessFontGeometry(Geometry, nullptr));
		CHECK(FPreprocessedFontGeometryWriter::GetDataSize(Geometry) == sizeof(bool));
	}

	SECTION("Font data that is not a font has no sub-faces and builds nothing")
	{
		const FFontFaceDataRef FontFaceData = FFontFaceData::MakeFontFaceData(TArray<uint8>{ 1, 2, 3, 4 });
		CHECK(GetAvailableSubFaces(FontFaceData).IsEmpty());
		// With the SDF text feature on, the build runs and finds no faces; with it off, the build doesn't run
		CHECK(EnsurePreprocessedFontGeometry(FontFaceData) == IsSdfTextFeatureEnabled());
		CHECK(FontFaceData->GetPreprocessedFontGeometries().IsEmpty());
	}

	SECTION("Roboto has one sub-face, whose geometry is built on the first call only")
	{
		const FFontFaceDataRef FontFaceData = FFontFaceData::MakeFontFaceData(LoadRoboto());
		const TArray<FString> SubFaces = GetAvailableSubFaces(FontFaceData);
		REQUIRE(SubFaces.Num() == 1);
		CHECK(SubFaces[0] == TEXT("Roboto (Regular)"));

		if (!IsSdfTextFeatureEnabled())
		{
			WARN("The SDF text feature is disabled, so only checking that no geometry is built.");
			CHECK_FALSE(EnsurePreprocessedFontGeometry(FontFaceData));
			CHECK(FontFaceData->GetPreprocessedFontGeometries().IsEmpty());
			return;
		}

		REQUIRE(EnsurePreprocessedFontGeometry(FontFaceData));
		REQUIRE(FontFaceData->GetPreprocessedFontGeometries().Num() == 1);
		const FontCore::FPreprocessedFontGeometry* const Geometries = FontFaceData->GetPreprocessedFontGeometries().GetData();
		CHECK(FPreprocessedFontGeometryWriter::GetDataSize(*Geometries) > sizeof(bool));

		CHECK_FALSE(EnsurePreprocessedFontGeometry(FontFaceData));
		CHECK(FontFaceData->GetPreprocessedFontGeometries().GetData() == Geometries);
	}
}

TEST_CASE("RenderCooker::An aborted transaction gives a font face its geometry from before the transaction back", "[RenderCooker][Fonts]")
{
#if UE_AUTORTFM
	const bool bRuntimeEnabled = AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled();
#else
	const bool bRuntimeEnabled = false;
#endif
	if (!bRuntimeEnabled)
	{
		WARN("Skipped: the AutoRTFM runtime is disabled, so nothing runs inside a transaction.");
		return;
	}
	if (!IsSdfTextFeatureEnabled())
	{
		WARN("Skipped: the SDF text feature is disabled, so no geometry is built.");
		return;
	}

	// FFontFaceData::SetData resets the geometries in the closed, and EnsurePreprocessedFontGeometry builds them again in the
	// open. The abort has to free the new ones and give the face the ones from before the transaction back.
	const TArray<uint8> FontFile = LoadRoboto();
	const FFontFaceDataRef FontFaceData = FFontFaceData::MakeFontFaceData(CopyTemp(FontFile));
	REQUIRE(EnsurePreprocessedFontGeometry(FontFaceData));
	const FontCore::FPreprocessedFontGeometry* const GeometriesBefore = FontFaceData->GetPreprocessedFontGeometries().GetData();
	const int32 NumBefore = FontFaceData->GetPreprocessedFontGeometries().Num();
	const SIZE_T SizeBefore = FontFaceData->GetAllocatedSize();
	REQUIRE(NumBefore > 0);

	bool bBuiltInTransaction = false;
	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&FontFaceData, &FontFile, &bBuiltInTransaction]()
	{
		FontFaceData->SetData(CopyTemp(FontFile));
		const bool bBuilt = EnsurePreprocessedFontGeometry(FontFaceData);
		UE_AUTORTFM_OPEN
		{
			bBuiltInTransaction = bBuilt;
		};
		AutoRTFM::AbortTransaction();
	});
	CHECK(Result == AutoRTFM::ETransactionResult::AbortedByRequest);
	CHECK(bBuiltInTransaction);
	CHECK(FontFaceData->GetPreprocessedFontGeometries().GetData() == GeometriesBefore);
	CHECK(FontFaceData->GetPreprocessedFontGeometries().Num() == NumBefore);
	CHECK(FontFaceData->GetAllocatedSize() == SizeBefore);
}

TEST_CASE("RenderCooker::A font face builds through the font build host RenderCooker registers", "[RenderCooker][Fonts]")
{
	// UFontFace::InitializeFromBulkData runs the build through RenderAssets' font build host. Only RenderCooker's lists
	// sub-faces; RenderAssets' default host leaves them empty in every process.
	const TArray<uint8> FontFile = LoadRoboto();

	SECTION("Without a UI renderer the sub-faces are not listed and no geometry is built")
	{
		TStrongObjectPtr<UFontFace> FontFace(NewObject<UFontFace>(GetTransientPackage()));
		FontFace->bEnableDistanceFieldRendering = true;
		FontFace->InitializeFromBulkData(TEXT("Roboto-Regular.ttf"), EFontHinting::Default, FontFile.GetData(), FontFile.Num());
		CHECK(FontFace->SubFaces.IsEmpty());
		CHECK(FontFace->FontFaceData->GetPreprocessedFontGeometries().IsEmpty());
	}

	SECTION("With a UI renderer the sub-faces are listed, and only a distance field face builds geometry")
	{
		FEditorFontHost FontHost;
		UE::RenderAssets::IFontHost& PreviousFontHost = UE::RenderAssets::GetFontHost();
		UE::RenderAssets::SetFontHost(&FontHost);
		ON_SCOPE_EXIT { UE::RenderAssets::SetFontHost(&PreviousFontHost); };

		for (const bool bDistanceField : { false, true })
		{
			INFO("Distance field rendering: " << bDistanceField);
			TStrongObjectPtr<UFontFace> FontFace(NewObject<UFontFace>(GetTransientPackage()));
			FontFace->bEnableDistanceFieldRendering = bDistanceField;
			FontFace->InitializeFromBulkData(TEXT("Roboto-Regular.ttf"), EFontHinting::Default, FontFile.GetData(), FontFile.Num());
			REQUIRE(FontFace->SubFaces.Num() == 1);
			CHECK(FontFace->SubFaces[0] == TEXT("Roboto (Regular)"));
			const TArrayView<const FontCore::FPreprocessedFontGeometry> Geometries = FontFace->FontFaceData->GetPreprocessedFontGeometries();
			REQUIRE(Geometries.Num() == (bDistanceField && IsSdfTextFeatureEnabled() ? 1 : 0));
			for (const FontCore::FPreprocessedFontGeometry& Geometry : Geometries)
			{
				CHECK(FPreprocessedFontGeometryWriter::GetDataSize(Geometry) > sizeof(bool));
			}
		}
	}
}

TEST_CASE("RenderCooker::Built font geometry reads back through FontCore, also after serialization", "[RenderCooker][Fonts]")
{
	if (!IsSdfTextFeatureEnabled())
	{
		WARN("Skipped: the SDF text feature is disabled, so no geometry is built.");
		return;
	}

	const FFontFaceDataRef FontFaceData = FFontFaceData::MakeFontFaceData(LoadRoboto());
	REQUIRE(EnsurePreprocessedFontGeometry(FontFaceData));
	REQUIRE(FontFaceData->GetPreprocessedFontGeometries().Num() == 1);
	const FontCore::FPreprocessedFontGeometry& Geometry = FontFaceData->GetPreprocessedFontGeometries()[0];

	// A cooked font file is this serialized form of the font face data, geometry included.
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	FontFaceData->Serialize(Writer);
	const FFontFaceDataRef LoadedFontFaceData = FFontFaceData::MakeFontFaceData();
	FMemoryReader Reader(Bytes);
	Reader.SetCustomVersions(Writer.GetCustomVersions());
	LoadedFontFaceData->Serialize(Reader);
	REQUIRE_FALSE(Reader.IsError());
	CHECK(Reader.AtEnd());
	REQUIRE(LoadedFontFaceData->GetPreprocessedFontGeometries().Num() == 1);
	const FontCore::FPreprocessedFontGeometry& Loaded = LoadedFontFaceData->GetPreprocessedFontGeometries()[0];
	TArray<uint8> ResavedBytes;
	FMemoryWriter Resaver(ResavedBytes);
	LoadedFontFaceData->Serialize(Resaver);
	CHECK(ResavedBytes == Bytes);

	// Covers all of Roboto's glyphs and indices past them, which read as glyphs without preprocessed data.
	constexpr uint8 DataFlags = FontCore::FPreprocessedGlyphGeometryView::FLAG_CONTOUR_WINDINGS | FontCore::FPreprocessedGlyphGeometryView::FLAG_FULL_GEOMETRY;
	int32 NumGlyphsWithData = 0;
	for (int32 GlyphIndex = 0; GlyphIndex < 4096; ++GlyphIndex)
	{
		const FontCore::FPreprocessedGlyphGeometryView View = Geometry.ViewGlyph(GlyphIndex);
		const FontCore::FPreprocessedGlyphGeometryView LoadedView = Loaded.ViewGlyph(GlyphIndex);
		INFO("Glyph " << GlyphIndex);
		CHECK(LoadedView.GetFlags() == View.GetFlags());
		CHECK(LoadedView.GetContourCount() == View.GetContourCount());
		if (View.GetFlags() & DataFlags)
		{
			++NumGlyphsWithData;
			CHECK(View.GetContourCount() > 0);
		}
	}
	// Some of Roboto's glyphs are not normalized for distance fields, so they carry winding or full geometry data.
	CHECK(NumGlyphsWithData > 0);
}

} // namespace UE::FontBuild::Tests

#endif // WITH_EDITOR && WITH_FREETYPE

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
