// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Math/Color.h"
#include "Misc/AutomationTest.h"
#include "Settings/AudioToolkitVectorscopePanelWidgetSettings.h"
#include "Widgets/SAudioToolkitVectorscopePanelWidget.h"

#if WITH_DEV_AUTOMATION_TESTS

#define AUDIO_TOOLKIT_VECTORSCOPE_PANEL_WIDGET_TEST_FLAGS (EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

// Settings pushed by the owner come back from GetSettings, read through the child widgets that hold the menu-editable parts.
// They are not reported back; only an edit in the context menu is.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitVectorscopePanelWidgetSettingsRoundTripTest, "AudioWidgetToolkit.VectorscopePanel.SettingsRoundTrip", AUDIO_TOOLKIT_VECTORSCOPE_PANEL_WIDGET_TEST_FLAGS)
bool FAudioToolkitVectorscopePanelWidgetSettingsRoundTripTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	int32 NumSettingsChanged = 0;

	const TSharedRef<SAudioToolkitVectorscopePanelWidget> Panel = SNew(SAudioToolkitVectorscopePanelWidget)
		.OnSettingsChanged_Lambda([&NumSettingsChanged](const FAudioToolkitVectorscopePanelWidgetSettings& InSettings)
		{
			++NumSettingsChanged;
		});

	FAudioToolkitVectorscopePanelWidgetSettings Settings;
	Settings.BackgroundSettings.FillPainterSettings.Color = FLinearColor(0.1f, 0.2f, 0.3f);
	Settings.ViewerSettings.LineColor = FSlateColor(FLinearColor(0.4f, 0.5f, 0.6f));
	Settings.ViewerSettings.LineThickness = 3.0f;
	Settings.ViewerSettings.ScaleFactor = 0.5f;
	Settings.GridSettings.GridColor = FSlateColor(FLinearColor(0.7f, 0.8f, 0.9f));
	Settings.GridSettings.GridThickness = 2.0f;
	Settings.bShowGrid = false;
	Settings.MaxPersistenceMs = 300.0f;
	Settings.PersistenceMs = 120.0f;
	Panel->SetSettings(Settings);

	const FAudioToolkitVectorscopePanelWidgetSettings ReadSettings = Panel->GetSettings();

	TestTrue(TEXT("Background color"), ReadSettings.BackgroundSettings.FillPainterSettings.Color.Equals(Settings.BackgroundSettings.FillPainterSettings.Color));
	TestTrue(TEXT("Line color"), ReadSettings.ViewerSettings.LineColor.GetSpecifiedColor().Equals(Settings.ViewerSettings.LineColor.GetSpecifiedColor()));
	TestEqual(TEXT("Line thickness"), ReadSettings.ViewerSettings.LineThickness, 3.0f);
	TestEqual(TEXT("Scale"), ReadSettings.ViewerSettings.ScaleFactor, 0.5f);
	TestTrue(TEXT("Grid color"), ReadSettings.GridSettings.GridColor.GetSpecifiedColor().Equals(Settings.GridSettings.GridColor.GetSpecifiedColor()));
	TestEqual(TEXT("Grid thickness"), ReadSettings.GridSettings.GridThickness, 2.0f);
	TestFalse(TEXT("Show grid"), ReadSettings.bShowGrid);
	TestEqual(TEXT("Max persistence"), ReadSettings.MaxPersistenceMs, 300.0f);
	TestEqual(TEXT("Persistence"), ReadSettings.PersistenceMs, 120.0f);
	TestEqual(TEXT("Settings changed events"), NumSettingsChanged, 0);

	return true;
}

#undef AUDIO_TOOLKIT_VECTORSCOPE_PANEL_WIDGET_TEST_FLAGS

#endif // WITH_DEV_AUTOMATION_TESTS
