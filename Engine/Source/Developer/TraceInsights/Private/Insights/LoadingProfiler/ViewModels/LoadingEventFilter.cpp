// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LoadingEventFilter.h"

// TraceInsightsCore
#include "InsightsCore/Timing/ViewModels/BaseTimingTrack.h"

// TraceInsights
#include "Insights/LoadingProfiler/Tracks/LoadingTimingTrack.h"
#include "Insights/LoadingProfiler/Tracks/RequestGroupTrack.h"

namespace UE::Insights::LoadingProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////

INSIGHTS_IMPLEMENT_RTTI(FLoadingEventFilter)

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FLoadingEventFilter::FilterTrack(const FBaseTimingTrack& InTrack) const
{
	return (LoadingPredicate && InTrack.Is<FLoadingTimingTrack>())
		|| (RequestPredicate && InTrack.Is<FRequestGroupTrack>());
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::LoadingProfiler
