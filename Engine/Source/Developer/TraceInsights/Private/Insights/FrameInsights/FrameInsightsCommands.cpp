// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FrameInsightsCommands.h"

#include "Internationalization/Internationalization.h"

// TraceInsights
#include "Insights/InsightsStyle.h"

////////////////////////////////////////////////////////////////////////////////////////////////////

#define LOCTEXT_NAMESPACE "UE::Insights::FrameInsights"

namespace UE::Insights::FrameInsights
{

////////////////////////////////////////////////////////////////////////////////////////////////////
// FFrameInsightsCommands
////////////////////////////////////////////////////////////////////////////////////////////////////

FFrameInsightsCommands::FFrameInsightsCommands()
	: TCommands<FFrameInsightsCommands>(
		TEXT("FrameInsightsCommands"),
		NSLOCTEXT("Contexts", "FrameInsightsCommands", "Insights - Frame Insights"),
		NAME_None,
		FInsightsStyle::GetStyleSetName())
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

// UI_COMMAND takes long for the compiler to optimize
UE_DISABLE_OPTIMIZATION_SHIP
void FFrameInsightsCommands::RegisterCommands()
{
	UI_COMMAND(ToggleFramesTrackVisibility,
		"Frames",
		"Toggles the visibility of the Frames panel.",
		EUserInterfaceActionType::ToggleButton,
		FInputChord());

	UI_COMMAND(ToggleFrameDetailsVisibility,
		"Frame Details",
		"Toggles the visibility of the Frame Details panel.",
		EUserInterfaceActionType::ToggleButton,
		FInputChord());
}
UE_ENABLE_OPTIMIZATION_SHIP

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights

#undef LOCTEXT_NAMESPACE
