// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Algo/BinarySearch.h"
#include "Containers/Array.h"
#include "Containers/BinaryHeap.h"
#include "Math/UnrealMathUtility.h"
#include "TraceServices/Containers/Allocators.h"
#include "TraceServices/Containers/Timelines.h"
#include "Common/PagedArray.h"
#include <limits>

namespace TraceServices
{

struct FStackedIntervalTimelineDefaultSettings
{
	enum
	{
		EventsPerPage = 65536
	};
};

/**
 * Like TIntervalTimeline, but intervals may overlap in any way (they don't need to nest).
 * Each interval is assigned to the lowest lane (depth) that is free when it begins, and the lane is released when it ends.
 */
template<typename EventType, typename SettingsType = FStackedIntervalTimelineDefaultSettings>
class TStackedIntervalTimeline
	: public ITimeline<EventType>
{
public:
	TStackedIntervalTimeline(ILinearAllocator& Allocator)
		: Events(Allocator, SettingsType::EventsPerPage)
	{
	}

	virtual ~TStackedIntervalTimeline() = default;
	virtual uint64 GetModCount() const override { return ModCount; }
	virtual uint64 GetEventCount() const override { return Events.Num(); }
	virtual const EventType& GetEvent(uint64 InIndex) const override { return Events[InIndex].Event; }
	double GetEventStartTime(uint64 InIndex) const { return Events[InIndex].StartTime; }
	double GetEventEndTime(uint64 InIndex) const { return Events[InIndex].EndTime; }
	virtual double GetStartTime() const override { return Events.Num() > 0 ? Events[0].StartTime : 0.0; }
	virtual double GetEndTime() const override { return MaxTime; }
	virtual void EnumerateEventsDownSampled(double IntervalStart, double IntervalEnd, double Resolution, typename ITimeline<EventType>::EventCallback Callback) const override { check(false); }
	virtual void EnumerateEventsDownSampled(double IntervalStart, double IntervalEnd, double Resolution, typename ITimeline<EventType>::EventRangeCallback Callback) const override { check(false); }
	virtual void EnumerateEvents(double IntervalStart, double IntervalEnd, typename ITimeline<EventType>::EventCallback Callback) const override
	{
		EnumerateEvents(IntervalStart, IntervalEnd, [&Callback](double InStartTime, double InEndTime, uint32 InDepth, const EventType& InEvent)
		{
			if (Callback(true, InStartTime, InEvent) == EEventEnumerate::Stop)
			{
				return EEventEnumerate::Stop;
			}
			if (Callback(false, InEndTime, InEvent) == EEventEnumerate::Stop)
			{
				return EEventEnumerate::Stop;
			}
			return EEventEnumerate::Continue;
		});
	}

	virtual void EnumerateEvents(double IntervalStart, double IntervalEnd, typename ITimeline<EventType>::EventRangeCallback Callback) const override
	{
		if (Events.Num() == 0)
		{
			return;
		}

		auto EventIterator = Events.GetIteratorFromPage(0);
		const FEventInternal* Event = EventIterator.GetCurrentItem();
		while (Event)
		{
			const FEventPage* Page = EventIterator.GetCurrentPage();
			if (Page->EndTime < IntervalStart || IntervalEnd < Page->BeginTime)
			{
				// Only the open events of a page that ends before the interval can overlap it.
				if (Page->OpenEvents > 0 && IntervalEnd >= Page->BeginTime)
				{
					if (EnumerateOpenEvents(*Page, IntervalStart, IntervalEnd, false, Callback) == EEventEnumerate::Stop)
					{
						return;
					}
				}
				if (!EventIterator.NextPage())
				{
					return;
				}
				Event = EventIterator.GetCurrentItem();
			}
			else
			{
				if (!(Event->EndTime < IntervalStart || IntervalEnd < Event->StartTime))
				{
					if (Callback(Event->StartTime, Event->EndTime, Event->Depth, Event->Event) == EEventEnumerate::Stop)
					{
						return;
					}
				}
				Event = EventIterator.NextItem();
			}
		}
	}

	virtual void EnumerateEventsBackwards(double IntervalEnd, double IntervalStart, typename ITimeline<EventType>::EventCallback Callback) const override
	{
		EnumerateEventsBackwards(IntervalEnd, IntervalStart, [&Callback](double InStartTime, double InEndTime, uint32 InDepth, const EventType& InEvent)
		{
			if (Callback(false, InEndTime, InEvent) == EEventEnumerate::Stop)
			{
				return EEventEnumerate::Stop;
			}
			if (Callback(true, InStartTime, InEvent) == EEventEnumerate::Stop)
			{
				return EEventEnumerate::Stop;
			}
			return EEventEnumerate::Continue;
		});
	}

	/** Enumerates the events in the reverse order they were added in. */
	virtual void EnumerateEventsBackwards(double IntervalEnd, double IntervalStart, typename ITimeline<EventType>::EventRangeCallback Callback) const override
	{
		if (Events.Num() == 0)
		{
			return;
		}

		auto EventIterator = Events.GetIteratorFromItem(Events.Num() - 1);
		const FEventInternal* Event = EventIterator.GetCurrentItem();
		while (Event)
		{
			const FEventPage* Page = EventIterator.GetCurrentPage();
			if (Page->EndTime < IntervalStart || IntervalEnd < Page->BeginTime)
			{
				// Only the open events of a page that ends before the interval can overlap it.
				if (Page->OpenEvents > 0 && IntervalEnd >= Page->BeginTime)
				{
					if (EnumerateOpenEvents(*Page, IntervalStart, IntervalEnd, true, Callback) == EEventEnumerate::Stop)
					{
						return;
					}
				}
				if (Page->BeginEventIndex == 0)
				{
					return;
				}
				// Continues with the last event of the previous page.
				Event = EventIterator.SetPosition(Page->BeginEventIndex - 1);
			}
			else
			{
				if (!(Event->EndTime < IntervalStart || IntervalEnd < Event->StartTime))
				{
					if (Callback(Event->StartTime, Event->EndTime, Event->Depth, Event->Event) == EEventEnumerate::Stop)
					{
						return;
					}
				}
				Event = EventIterator.PrevItem();
			}
		}
	}

	EventType& EditEvent(uint64 InIndex)
	{
		++ModCount;
		return Events[InIndex].Event;
	}

	uint64 AppendBeginEvent(double StartTime, const EventType& Event)
	{
		return EmplaceBeginEvent(StartTime, Event);
	}

	template <typename... ArgsType>
	uint64 EmplaceBeginEvent(double StartTime, ArgsType&&... Args)
	{
		uint32 Depth = 0;

		if (FreeLanes.IsEmpty())
		{
			Depth = MaxLane++;
		}
		else
		{
			Depth = FreeLanes.Top();
			FreeLanes.Pop();
		}

		MaxTime = FMath::Max(MaxTime, StartTime);

		uint64 Index = Events.Num();
		Events.EmplaceBack(StartTime, std::numeric_limits<double>::infinity(), Depth, Forward<ArgsType>(Args)...);

		FEventPage* LastPage = Events.GetLastPage();
		if (LastPage != CurrentPage)
		{
			CurrentPage = LastPage;
			LastPage->BeginTime = StartTime;
			LastPage->EndTime = StartTime;
			LastPage->BeginEventIndex = Index;
		}
		else
		{
			LastPage->BeginTime = FMath::Min(LastPage->BeginTime, StartTime);
			LastPage->EndTime = FMath::Max(LastPage->EndTime, StartTime);
		}

		LastPage->EndEventIndex = Index + 1;

		++ModCount;
		++LastPage->OpenEvents;
		OpenEventIndices.Add(Index);

		return Index;
	}

	EventType& EndEvent(uint64 EventIndex, double EndTime)
	{
		check(EventIndex < Events.Num());

		FEventInternal& EventInternal = Events[EventIndex];
		EventInternal.EndTime = EndTime;

		FEventPage* Page = Events.GetItemPage(EventIndex);
		Page->EndTime = FMath::Max(Page->EndTime, EndTime);
		MaxTime = FMath::Max(MaxTime, EndTime);

		FreeLanes.Add(EventInternal.Depth, EventInternal.Depth);

		++ModCount;
		check(Page->OpenEvents > 0);
		--Page->OpenEvents;

		const int32 OpenEventIndex = Algo::BinarySearch(OpenEventIndices, EventIndex);
		check(OpenEventIndex != INDEX_NONE);
		OpenEventIndices.RemoveAt(OpenEventIndex, EAllowShrinking::No);

		return EventInternal.Event;
	}

	virtual bool GetEventInfo(double InTime, double DeltaTime, int32 Depth, typename ITimeline<EventType>::FTimelineEventInfo& EventInfo) const override
	{
		//Not implemented
		check(false);
		return false;
	}

private:
	struct FEventInternal
	{
		double StartTime;
		double EndTime;
		uint32 Depth;
		EventType Event;

		FEventInternal() = default;
		FEventInternal(double InStartTime, double InEndTime, uint32 InDepth, EventType InEvent)
			: StartTime(InStartTime)
			, EndTime(InEndTime)
			, Depth(InDepth)
			, Event(MoveTempIfPossible(InEvent))
		{ }
	};

	struct FEventPage
	{
		double BeginTime = 0.0;
		double EndTime = 0.0;
		uint64 BeginEventIndex = 0;
		uint64 EndEventIndex = 0;
		FEventInternal* Items = nullptr;
		uint64 Count = 0;
		uint64 OpenEvents = 0;
	};

	EEventEnumerate EnumerateOpenEvents(const FEventPage& Page, double IntervalStart, double IntervalEnd, bool bBackwards, typename ITimeline<EventType>::EventRangeCallback Callback) const
	{
		const int32 FirstIndex = Algo::LowerBound(OpenEventIndices, Page.BeginEventIndex);
		const int32 EndIndex = Algo::LowerBound(OpenEventIndices, Page.EndEventIndex);
		for (int32 Offset = 0; Offset < EndIndex - FirstIndex; ++Offset)
		{
			const FEventInternal& Event = Events[OpenEventIndices[bBackwards ? EndIndex - 1 - Offset : FirstIndex + Offset]];
			if (!(Event.EndTime < IntervalStart || IntervalEnd < Event.StartTime))
			{
				if (Callback(Event.StartTime, Event.EndTime, Event.Depth, Event.Event) == EEventEnumerate::Stop)
				{
					return EEventEnumerate::Stop;
				}
			}
		}
		return EEventEnumerate::Continue;
	}

	TPagedArray<FEventInternal, FEventPage> Events;
	/** Indices of the events that haven't ended yet, in ascending order. */
	TArray<uint64> OpenEventIndices;
	FBinaryHeap<uint32> FreeLanes;
	FEventPage* CurrentPage = nullptr;
	uint64 ModCount = 0;
	double MaxTime = 0.0;
	uint32 MaxLane = 0;
};

} // namespace TraceServices
