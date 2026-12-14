// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TimingTrackIntervalFilterContext.h"

// TraceInsightsCore
#include "InsightsCore/Timing/ViewModels/BaseTimingTrack.h"

namespace UE::Insights::TimingProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FTimingTrackIntervalFilterContext::HasData(int32 Key) const
{
	switch (Key)
	{
	case static_cast<int32>(EFilterField::StartTime):
	case static_cast<int32>(EFilterField::EndTime):
	case static_cast<int32>(EFilterField::Duration):
	case static_cast<int32>(EFilterField::TrackName):
		return true;
	default:
		return false;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

EFilterDataType FTimingTrackIntervalFilterContext::GetDataType(int32 Key) const
{
	switch (Key)
	{
	case static_cast<int32>(EFilterField::StartTime):
	case static_cast<int32>(EFilterField::EndTime):
	case static_cast<int32>(EFilterField::Duration):
		return EFilterDataType::Double;
	case static_cast<int32>(EFilterField::TrackName):
		return EFilterDataType::String;
	default:
		return EFilterDataType::Void;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

double FTimingTrackIntervalFilterContext::GetDataAsDouble(int32 Key) const
{
	if (Key == static_cast<int32>(EFilterField::StartTime))
	{
		return StartTime;
	}
	if (Key == static_cast<int32>(EFilterField::EndTime))
	{
		return EndTime;
	}
	if (Key == static_cast<int32>(EFilterField::Duration))
	{
		return EndTime - StartTime;
	}
	return 0.0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const FString& FTimingTrackIntervalFilterContext::GetDataAsString(int32 Key) const
{
	if (Key == static_cast<int32>(EFilterField::TrackName))
	{
		return Track.GetName();
	}
	return EmptyString;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::TimingProfiler
