// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "EditorCameraPreview.h"

namespace UE::Editor::Tests
{
	BEGIN_DEFINE_SPEC(FEditorCameraPreviewSizingSpec, "Editor.Settings.CameraPreview", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	END_DEFINE_SPEC(FEditorCameraPreviewSizingSpec)

	void FEditorCameraPreviewSizingSpec::Define()
	{
		using namespace UE::UnrealEd::CameraPreview;

		It("Clamps the preview height", [this]
		{
			constexpr float ParentViewportHeight = 1080.0f;

			TestEqual(TEXT("A tiny preview size gives the minimum height"), GetPreviewHeight(0.01f, ParentViewportHeight), MinPreviewHeight);
			TestEqual(TEXT("A huge preview size gives the maximum height"), GetPreviewHeight(1000.0f, ParentViewportHeight), MaxPreviewHeight);
		});

		It("Converts a height back to the preview size that gives it", [this]
		{
			constexpr float ParentViewportHeight = 1080.0f;

			for (const float PreviewSize : { 1.0f, 2.5f, 4.0f, 6.0f })
			{
				const float PreviewHeight = GetPreviewHeight(PreviewSize, ParentViewportHeight);
				TestEqual(FString::Printf(TEXT("Round trip of preview size %.2f"), PreviewSize), GetPreviewSizeForHeight(PreviewHeight, ParentViewportHeight), PreviewSize, KINDA_SMALL_NUMBER);
			}
		});

		It("Keeps the preview size in the menu range", [this]
		{
			constexpr float ParentViewportHeight = 1080.0f;

			TestEqual(TEXT("Dragging far down gives the minimum preview size"), GetPreviewSizeForHeight(-500.0f, ParentViewportHeight), MinPreviewSize);
			TestEqual(TEXT("Dragging far up on a short viewport gives the maximum preview size"), GetPreviewSizeForHeight(5000.0f, 100.0f), MaxPreviewSize);
			TestEqual(TEXT("A viewport with no height gives the maximum preview size"), GetPreviewSizeForHeight(100.0f, 0.0f), MaxPreviewSize);
		});
	}
}

#endif // WITH_AUTOMATION_TESTS
