// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

// TraceInsightsCore
#include "InsightsCore/Filter/ViewModels/Filters.h"

class FBaseTimingTrack;

namespace UE::Insights::TimingProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////

class FTimingTrackIntervalFilterContext : public FBaseFilterContext
{
public:
	explicit FTimingTrackIntervalFilterContext(const FBaseTimingTrack& InTrack)
		: Track(InTrack)
	{
	}
	virtual ~FTimingTrackIntervalFilterContext() = default;

	virtual bool HasData(int32 Key) const override;
	virtual EFilterDataType GetDataType(int32 Key) const override;
	virtual double GetDataAsDouble(int32 Key) const override;
	virtual const FString& GetDataAsString(int32 Key) const override;

	void SetInterval(double InStartTime, double InEndTime)
	{
		StartTime = InStartTime;
		EndTime = InEndTime;
	}

private:
	const FBaseTimingTrack& Track;
	double StartTime = 0.0;
	double EndTime = 0.0;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::TimingProfiler
