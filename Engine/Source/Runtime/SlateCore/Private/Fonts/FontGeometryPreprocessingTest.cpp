// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_WORKER && WITH_EDITOR && WITH_FREETYPE

#include "Fonts/FontGeometryPreprocessing.h"

/** PreprocessFontGeometry must reject a null FreeType face (a sub-face that FreeType failed to open). */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCorePreprocessFontGeometryNullFaceTest, "Slate.Core.Fonts.PreprocessGeometryNullFace", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FSlateCorePreprocessFontGeometryNullFaceTest::RunTest(const FString& Parameters)
{
	UE::Slate::FPreprocessedFontGeometry Geometry;
	const bool bResult = UE::Slate::PreprocessFontGeometry(Geometry, nullptr);
	TestFalse(TEXT("PreprocessFontGeometry fails for a null face"), bResult);
	return true;
}

#endif // WITH_AUTOMATION_WORKER && WITH_EDITOR && WITH_FREETYPE
