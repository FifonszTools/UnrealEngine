// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FrameInsightsTabState.h"

// TraceInsights
#include "Insights/TimingProfiler/ViewModels/FrameTypeViewModel.h"

namespace UE::Insights::FrameInsights
{

////////////////////////////////////////////////////////////////////////////////////////////////////

FFrameInsightsTabState::FFrameInsightsTabState()
	: FrameType(TimingProfiler::FFrameTypeCollectionViewModel::GetDefault().FrameType)
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights
