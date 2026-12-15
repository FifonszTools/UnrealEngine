// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "MainLoopWindowSettings.h"

#include "TestHarness.h"

TEST_CASE("MainLoop::WindowSize", "[MainLoop][Smoke]")
{
	UE::MainLoop::FWindowSettings Settings;
	Settings.Size = { 1280, 720 };
	const FIntPoint Display(390, 844);

	// A host that sizes the window, such as a browser page sizing its canvas, gives the size: the settings' default size
	// reset a page's canvas to 1280x720 at start-up.
	CHECK(UE::MainLoop::GetWindowSize(Settings, Display, /*bDisplayDecidesSize*/ true) == Display);
	CHECK(UE::MainLoop::GetWindowSize(Settings, Display, /*bDisplayDecidesSize*/ false) == FIntPoint(1280, 720));
}

#endif // WITH_LOW_LEVEL_TESTS
