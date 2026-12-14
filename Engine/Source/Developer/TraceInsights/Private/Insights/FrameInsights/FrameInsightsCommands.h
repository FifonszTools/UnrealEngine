// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Framework/Commands/Commands.h"
#include "Framework/Commands/UIAction.h"

namespace UE::Insights::FrameInsights
{

////////////////////////////////////////////////////////////////////////////////////////////////////
/**
 * Class that holds the Frame Insights commands. Each window maps them into its own command list.
 */
class FFrameInsightsCommands : public TCommands<FFrameInsightsCommands>
{
public:
	/** Default constructor. */
	FFrameInsightsCommands();

	/** Initialize commands. */
	virtual void RegisterCommands() override;

public:
	/** Toggles visibility for the Frames panel. Per window, custom command. */
	TSharedPtr<FUICommandInfo> ToggleFramesTrackVisibility;

	/** Toggles visibility for the Frame Details panel. Per window, custom command. */
	TSharedPtr<FUICommandInfo> ToggleFrameDetailsVisibility;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights
