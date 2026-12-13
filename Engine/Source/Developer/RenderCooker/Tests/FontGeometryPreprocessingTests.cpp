// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Builds the sub-face list and the preprocessed glyph geometry of a font face, in and out of AutoRTFM transactions.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "Fonts/FontGeometryPreprocessing.h"

#if WITH_EDITOR && WITH_FREETYPE

#include "AutoRTFM.h"
#include "Fonts/CompositeFont.h"
#include "Fonts/FontCache.h"
#include "Fonts/PreprocessedFontGeometry.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "TestHarness.h"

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

} // namespace UE::FontBuild::Tests

#endif // WITH_EDITOR && WITH_FREETYPE

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
