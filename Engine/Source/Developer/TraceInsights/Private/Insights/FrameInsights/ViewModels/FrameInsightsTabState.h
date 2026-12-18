// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "ProfilingDebugging/MiscTrace.h" // for ETraceFrameType

namespace UE::Insights::FrameInsights
{

////////////////////////////////////////////////////////////////////////////////////////////////////
/**
 * The state of one Frame Insights tab. Nothing in it is shared with another tab or with Timing Insights.
 * It is plain data, and nothing in it is saved.
 */
class FFrameInsightsTabState
{
public:
	/** Starts on the default frame type, Game. */
	FFrameInsightsTabState();

	/** Selects a frame type. */
	void SetFrameType(ETraceFrameType InFrameType) { FrameType = InFrameType; }

	/** The selected frame type. */
	ETraceFrameType GetFrameType() const { return FrameType; }

private:
	ETraceFrameType FrameType;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights
