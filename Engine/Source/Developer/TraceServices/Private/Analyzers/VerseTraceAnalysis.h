// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "Templates/Tuple.h"

#include "Trace/Analyzer.h"

namespace TraceServices
{

class IAnalysisSession;
class FTimingProfilerProvider;

class FVerseAnalyzer : public UE::Trace::IAnalyzer
{
private:
	enum : uint16
	{
		RouteId_DeclareString,
		RouteId_BytecodeSample,
		RouteId_NativeSample,
	};

public:
	FVerseAnalyzer(IAnalysisSession& Session, FTimingProfilerProvider& InTimingProfilerProvider);
	virtual void OnAnalysisBegin(const FOnAnalysisContext& Context) override;
	virtual void OnAnalysisEnd() override;
	virtual bool OnEvent(uint16 RouteId, EStyle Style, const FOnEventContext& Context) override;

	struct FSampleTiming
	{
		double Time = 0.0;
		// How long the Sampling thread slept before requesting the sample; 0 if it wasn't requested.
		double SleepGap = 0.0;
		// When the sampled context last entered the VM from the top level, if bHasRunningSince.
		double RunningSinceTime = 0.0;
		// False in traces without the RunningSince field.
		bool bHasRunningSince = false;
	};

	struct FSampleGap
	{
		double PreviousEndTime = 0.0;
		double NextStartTime = 0.0;
		// Nothing is drawn between the two, so their stacks can share events.
		bool bShareStack = false;
	};

	// Where the previous sample ends and the next one starts; Previous is null for the first sample. A sample ends at its
	// time and starts at the previous sample if its context has run Verse since before then. Otherwise it starts when its
	// context started running Verse or one sleep before its time, whichever is earlier, and never before the previous
	// sample or the start of the trace: a sample in a short run of Verse stands for about the time between requests, and
	// a long native call at the start of a run is drawn whole.
	static FSampleGap ComputeSampleGap(const FSampleTiming* Previous, const FSampleTiming& Next);
	static double ComputeLastSampleEndTime(const FSampleTiming& Last);

	// How many outer frames two consecutive samples that share a stack have in common.
	static int32 ComputeSharedStackSize(TArrayView<const uint32> PreviousStack, TArrayView<const uint32> NextStack);

	// The metadata timer id of a ">bytecode" or ">native" sample leaf: a CBOR map {Offset, Line}. Samples with the same leaf
	// timer, call site, offset and line share one. A ">native" leaf's id is mapped to its call site in the provider.
	// NativeCallSiteId is invalid for ">bytecode" leaves. Call it in an edit scope.
	uint32 GetOrAddSampleMetadata(uint32 LeafTimerId, uint32 NativeCallSiteId, int32 Offset, int32 Line);

private:
	uint32 GetOrAddVerseTimerId(uint32 StringId);
	uint32 GetVerseBytecodeTimerId();
	uint32 GetVerseNativeTimerId();

private:
	IAnalysisSession& Session;
	FTimingProfilerProvider& TimingProfilerProvider;

	TArray<uint32> LastSampleStack;
	FSampleTiming LastSample;
	uint32 NumSamples = 0;
	uint32 NumNativeSamples = 0;
	int32 MaxStackSize = 0;

	TMap<uint32, uint32> Timers; // string id -> timer id
	using FSampleMetadataKey = TTuple<uint32, uint32, int32, int32>; // leaf timer, call site, offset, line
	TMap<FSampleMetadataKey, uint32> SampleMetadataIds;
	uint32 BytecodeTimerId = 0;
	uint32 NativeTimerId = 0;
	uint32 NumVerseTimers = 0;

	// Width of a sample in traces that don't carry RunningSince.
	static constexpr double MaxSampleDuration = 0.002; // 2ms
	static constexpr FStringView UnknownTimerName = TEXTVIEW("<unknown>");
};

} // namespace TraceServices
