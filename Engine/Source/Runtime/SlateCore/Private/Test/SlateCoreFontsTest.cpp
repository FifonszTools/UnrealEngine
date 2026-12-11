// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_WORKER

#include "SlateCoreTestHelpers.h"

// Tests for fonts and text shaping (Fonts/) with fonts that failed to load.

/** Shaping text with a font that failed to load must not dereference the missing FreeType face. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCoreShapeTextWithFailedFontTest, "Slate.Core.Fonts.ShapeTextWithFailedFont", UE::Slate::Test::CoreHelpers::TestFlags)
bool FSlateCoreShapeTextWithFailedFontTest::RunTest(const FString& Parameters)
{
	FSlateRenderer* Renderer = FSlateApplicationBase::IsInitialized() ? FSlateApplicationBase::Get().GetRenderer() : nullptr;
	if (!Renderer)
	{
		AddWarning(TEXT("No Slate renderer, no font cache to test."));
		return true;
	}

	// The font loading code reports the missing file (with an ensure in FFreeTypeFace).
	UE::Slate::Test::CoreHelpers::AddExpectedEnsure(*this);
	AddExpectedError(TEXT("SlateCoreFontsTestMissingFont"), EAutomationExpectedErrorFlags::Contains, -1);

	const FString MissingFontFilename = FPaths::Combine(FPaths::ProjectIntermediateDir(), TEXT("SlateCoreFontsTestMissingFont.ttf"));
	TSharedRef<FStandaloneCompositeFont> CompositeFont = MakeShared<FStandaloneCompositeFont>(TEXT("Regular"), MissingFontFilename, EFontHinting::Default, EFontLoadingPolicy::Stream);
	const FSlateFontInfo FontInfo(CompositeFont, 12.f);

	// The face is used for U+0000 even if it failed to load.
	const FString Text = FString::ConstructFromPtrSize(TEXT("A\0B"), 3);

	TSharedRef<FSlateFontCache> FontCache = Renderer->GetFontCache();
	FShapedGlyphSequenceRef KerningOnly = FontCache->ShapeUnidirectionalText(Text, FontInfo, 1.f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::KerningOnly);
	FShapedGlyphSequenceRef FullShaping = FontCache->ShapeUnidirectionalText(Text, FontInfo, 1.f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::FullShaping);
	TestTrue(TEXT("Kerning only shaping returns"), KerningOnly->GetGlyphsToRender().Num() >= 0);
	TestTrue(TEXT("Full shaping returns"), FullShaping->GetGlyphsToRender().Num() >= 0);

	// The cache keeps a raw pointer to the composite font, which is destroyed when this test returns.
	FontCache->FlushCompositeFont(*CompositeFont);
	return true;
}

#endif // WITH_AUTOMATION_WORKER
