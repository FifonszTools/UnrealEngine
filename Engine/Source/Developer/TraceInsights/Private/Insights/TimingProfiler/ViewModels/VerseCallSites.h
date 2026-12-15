// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"

// TraceServices
#include "TraceServices/Model/TimingProfiler.h"

class FMenuBuilder;
class FUICommandInfo;

namespace UE::Insights::TimingProfiler
{

class FTimerNode;

////////////////////////////////////////////////////////////////////////////////////////////////////

/** A native function's samples called from one caller and line. */
struct FVerseCallSite
{
	uint32 CallerTimerId = TraceServices::FVerseNativeCallSite::NoCaller;
	uint32 Line = 0;
	uint32 SampleCount = 0;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

/** Where the native functions were called from in one time interval, by sample count. */
class FVerseCallSiteTable
{
public:
	/** Counts the native samples in (StartTime, EndTime]. Call it in a session read scope. */
	static FVerseCallSiteTable Build(const TraceServices::ITimingProfilerProvider& Provider, double StartTime, double EndTime);

	/** The call sites of a native, most samples first; empty for any other timer. */
	TConstArrayView<FVerseCallSite> GetCallSites(uint32 NativeTimerId) const;

	TArray<uint32> GetNativeTimerIds() const;

private:
	TMap<uint32, TArray<FVerseCallSite>> CallSitesByNative;
};

/** A Callers or Callees row's call sites from the butterfly's counts, most samples first. Call it in a session read scope. */
TArray<FVerseCallSite> MakeVerseCallSites(const TraceServices::ITimingProfilerProvider& Provider, TConstArrayView<TraceServices::FVerseNativeCallSiteSampleCount> Counts);

////////////////////////////////////////////////////////////////////////////////////////////////////

/** The call site of a Timing view event: that of its first native sample. */
struct FVerseSpanCallSite
{
	TOptional<TraceServices::FVerseNativeCallSite> CallSite;

	/** The first MaxSamplePoints sample points of the span, the most searched, had no call site. */
	bool bSampleLimitReached = false;

	static constexpr int32 MaxSamplePoints = 4096;
};

/** Whether the samples saw a timer called as a native function. Call it in a session read scope. */
bool IsVerseNativeTimer(const TraceServices::ITimingProfilerProvider& Provider, uint32 TimerId);

/** Whether a timer is the ">native" leaf the Verse analyzer adds under the native function of each native sample. */
bool IsVerseNativeLeaf(const TraceServices::FTimingProfilerTimer& Timer);

/** Whether a timer is the ">bytecode" leaf the Verse analyzer adds under the function of each bytecode sample. */
bool IsVerseBytecodeLeaf(const TraceServices::FTimingProfilerTimer& Timer);

/** The line in a Verse sample leaf's metadata, or 0 when it has none. */
uint32 ReadVerseSampleLine(TArrayView<const uint8> Metadata);

/**
 * The call site of the first native sample in (StartTime, EndTime] whose native is at NativeDepth on the sampled stack. Inside a
 * Timing view event's span, that native is the event at that depth, never a nested call of it. Call it in a session read scope.
 */
FVerseSpanCallSite FindVerseCallSiteInSpan(const TraceServices::ITimingProfilerProvider& Provider, double StartTime, double EndTime, uint32 NativeDepth);

////////////////////////////////////////////////////////////////////////////////////////////////////

/** "<name> - <file name> (<line>)": a call site by its caller, or a source location by its function. An empty File or a 0 Line is left out. */
FText MakeVerseSourceName(FStringView Name, FStringView File, uint32 Line);

/** "<count> samples (<share>)", the share being of TotalSampleCount. */
FText MakeVerseCallSiteSamplesText(uint32 SampleCount, uint32 TotalSampleCount);

/**
 * Adds a timer node's source entry to a context menu: Open Call Site when the node has call sites, which only natives have, and Open
 * Source otherwise. Node is null without a valid selection.
 */
void AddTimerNodeSourceMenuEntry(FMenuBuilder& MenuBuilder, TSharedPtr<const FUICommandInfo> OpenSourceCommand, const FTimerNode* Node);

/** The Source line of a native's row tooltip: "Called from <caller>" and "<file> (<line>)". False when the node has no call sites. */
bool GetVerseCallSiteSourceText(const FTimerNode& Node, FText& OutSourcePrefix, FText& OutSourceSuffix);

/**
 * "Called from" for a Timing view event: its call site named as by MakeVerseSourceName, or a note when the sample limit was reached
 * first. Empty otherwise. Call it in a session read scope.
 */
FString GetVerseSpanCallSiteText(const TraceServices::ITimingProfilerProvider& Provider, const FVerseSpanCallSite& SpanCallSite);

/**
 * Adds a Timing view event's Open Call Site section. It takes the session read scope to name the call site and looks up local
 * files after it, so call it outside a read scope.
 */
void AddVerseSpanCallSiteMenuSection(FMenuBuilder& MenuBuilder, const FVerseSpanCallSite& SpanCallSite);

/** Where a Timing view event that isn't a native call opens: a function's definition, or the line a ">bytecode" leaf sampled. */
struct FVerseSourceLocation
{
	FString FunctionName;
	FString File;
	uint32 Line = 0;
};

/** Adds a Timing view event's Open Source section. It looks up local files, so call it outside a session read scope. */
void AddVerseSourceMenuSection(FMenuBuilder& MenuBuilder, const FVerseSourceLocation& Location);

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::TimingProfiler
