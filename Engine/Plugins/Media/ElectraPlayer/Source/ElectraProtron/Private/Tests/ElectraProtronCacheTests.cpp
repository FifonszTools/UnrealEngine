// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "ElectraTextureSample.h"
#include "IMediaTextureSample.h"
#include "IMediaTimeSource.h"
#include "Math/Range.h"
#include "Math/RangeSet.h"
#include "Misc/AutomationTest.h"
#include "Misc/Timespan.h"
#include "Player/ElectraProtronPlayerCache.h"
#include "Templates/SharedPointer.h"

namespace ElectraProtronCacheTests
{
	constexpr EAutomationTestFlags ProtronCacheTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Duration of one test frame. */
	const FTimespan FrameDuration = FTimespan::FromMilliseconds(40.0);

	inline FTimespan FrameTime(double InFrame)
	{
		return FTimespan(static_cast<int64>(InFrame * static_cast<double>(FrameDuration.GetTicks())));
	}

	TSharedRef<IMediaTextureSample, ESPMode::ThreadSafe> MakeFrame(int32 InFrame)
	{
		TSharedRef<FElectraTextureSample, ESPMode::ThreadSafe> Sample = MakeShared<FElectraTextureSample, ESPMode::ThreadSafe>();
		Sample->SetTime(FMediaTimeStamp(FrameTime(InFrame), 0, 0));
		Sample->SetDuration(FrameDuration);
		return Sample;
	}

	/** Creates a cache with the given window sizes and a playback range of InMovieFrames frames, and adds the listed frames. */
	void SetupCache(FProtronVideoCache& OutCache, int32 InAhead, int32 InBehind, int32 InMovieFrames, const TArray<int32>& InFrames)
	{
		OutCache.SetMaxFramesToCache(InAhead, InBehind);
		OutCache.SetPlaybackRange(TRange<FTimespan>(FTimespan::Zero(), FrameTime(InMovieFrames)));
		for (int32 Frame : InFrames)
		{
			OutCache.AddFrame(MakeFrame(Frame), FrameTime(Frame), FrameDuration);
		}
	}

	TArray<int32> FrameList(int32 InFirst, int32 InLast)
	{
		TArray<int32> Frames;
		for (int32 Frame = InFirst; Frame <= InLast; ++Frame)
		{
			Frames.Add(Frame);
		}
		return Frames;
	}

	TRange<FMediaTimeStamp> Request(double InStartFrame, double InEndFrame, int32 InSequence = 0, int32 InLoop = 0)
	{
		return TRange<FMediaTimeStamp>(FMediaTimeStamp(FrameTime(InStartFrame), InSequence, InLoop), FMediaTimeStamp(FrameTime(InEndFrame), InSequence, InLoop));
	}

	/** Returns a string of the cached frame numbers, for example "4-12" or "0-3,27-39", for readable failures. */
	FString CachedFrames(FProtronVideoCache& InCache, int32 InMovieFrames)
	{
		FString Result;
		int32 RunStart = -1;
		for (int32 Frame = 0; Frame <= InMovieFrames; ++Frame)
		{
			const bool bHas = Frame < InMovieFrames && InCache.Contains(FrameTime(Frame));
			if (bHas && RunStart < 0)
			{
				RunStart = Frame;
			}
			else if (!bHas && RunStart >= 0)
			{
				Result += FString::Printf(TEXT("%s%d-%d"), Result.IsEmpty() ? TEXT("") : TEXT(","), RunStart, Frame - 1);
				RunStart = -1;
			}
		}
		return Result;
	}
}

using namespace ElectraProtronCacheTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCacheAddFindTest, "Media.Electra.Contract.ProtronCache.AddKeepsFramesSortedAndUnique", ProtronCacheTestFlags)
bool FElectraProtronCacheAddFindTest::RunTest(const FString& Parameters)
{
	FProtronVideoCache Cache;
	SetupCache(Cache, 4, 4, 10, { 3, 0, 4, 1, 2 });
	TestEqual(TEXT("frame 0 is first"), Cache.Find(FrameTime(0)), 0);
	TestEqual(TEXT("frame 3 is at index 3"), Cache.Find(FrameTime(3)), 3);
	TestEqual(TEXT("frame 4 is last"), Cache.Find(FrameTime(4)), 4);
	TestEqual(TEXT("unknown time"), Cache.Find(FrameTime(2.5)), (int32)INDEX_NONE);
	TestFalse(TEXT("not a frame start"), Cache.Contains(FrameTime(2.5)));
	Cache.AddFrame(MakeFrame(2), FrameTime(2), FrameDuration);
	TestEqual(TEXT("adding a known time does not duplicate"), Cache.Find(FrameTime(4)), 4);
	TRangeSet<FTimespan> State;
	Cache.QueryCacheState(State);
	TestTrue(TEXT("cached span includes frame 0"), State.Contains(FrameTime(0.5)));
	TestTrue(TEXT("cached span includes frame 4"), State.Contains(FrameTime(4.5)));
	TestFalse(TEXT("cached span ends after frame 4"), State.Contains(FrameTime(5.5)));
	Cache.Empty();
	TestFalse(TEXT("empty removes everything"), Cache.Contains(FrameTime(0)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCacheCanAcceptTest, "Media.Electra.Contract.ProtronCache.CanAcceptLimitsFramesAhead", ProtronCacheTestFlags)
bool FElectraProtronCacheCanAcceptTest::RunTest(const FString& Parameters)
{
	FProtronVideoCache Cache;
	SetupCache(Cache, 4, 4, 20, {});
	TestTrue(TEXT("an empty cache accepts anything"), Cache.CanAccept(FrameTime(7)));
	SetupCache(Cache, 4, 4, 20, { 0, 1, 2, 3 });
	TestTrue(TEXT("three frames ahead of the read position: room for one more"), Cache.CanAccept(FrameTime(4)));
	Cache.AddFrame(MakeFrame(4), FrameTime(4), FrameDuration);
	TestFalse(TEXT("four frames ahead: no more"), Cache.CanAccept(FrameTime(5)));
	TestTrue(TEXT("a frame already cached is accepted again"), Cache.CanAccept(FrameTime(2)));
	Cache.SetPlaybackRate(-1.0f);
	TestTrue(TEXT("in reverse nothing is cached before the read position"), Cache.CanAccept(FrameTime(19)));
	Cache.SetPlaybackRate(1.0f);
	SetupCache(Cache, 4, 4, 20, FrameList(0, 7));
	TestFalse(TEXT("a full cache accepts no new frame"), Cache.CanAccept(FrameTime(12)));
	Cache.SeekIssuedTo(FrameTime(30));
	TestTrue(TEXT("after a seek to an uncached time anything is accepted"), Cache.CanAccept(FrameTime(12)));
	TestFalse(TEXT("seek to an uncached time empties the cache"), Cache.Contains(FrameTime(0)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCacheGetFrameTest, "Media.Electra.Contract.ProtronCache.GetFrameHitMissAndPurge", ProtronCacheTestFlags)
bool FElectraProtronCacheGetFrameTest::RunTest(const FString& Parameters)
{
	FProtronVideoCache Cache;
	SetupCache(Cache, 8, 8, 10, FrameList(0, 4));
	TSharedPtr<IMediaTextureSample, ESPMode::ThreadSafe> Frame;
	TestEqual(TEXT("frame 2 is found"), Cache.GetFrame(Frame, Request(2.0, 3.0, 5, 0), false, false, false), FProtronVideoCache::EGetResult::Hit);
	if (TestTrue(TEXT("a frame is returned"), Frame.IsValid()))
	{
		TestEqual(TEXT("frame time"), Frame->GetTime().GetTime(), FrameTime(2));
		TestEqual(TEXT("frame gets the requested sequence index"), Frame->GetTime().GetSequenceIndex(), 5);
	}
	Frame.Reset();
	TestEqual(TEXT("request without a cached frame purges"), Cache.GetFrame(Frame, Request(7.0, 8.0), false, false, false), FProtronVideoCache::EGetResult::PurgedEmpty);
	TestFalse(TEXT("no frame returned"), Frame.IsValid());
	TestFalse(TEXT("cache is empty after purge"), Cache.Contains(FrameTime(2)));
	TestEqual(TEXT("an empty cache reports a miss"), Cache.GetFrame(Frame, Request(2.0, 3.0), false, false, false), FProtronVideoCache::EGetResult::Miss);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCacheMatchOrderTest, "Media.Electra.Contract.ProtronCache.FirstAndLastMatchOnEqualOverlap", ProtronCacheTestFlags)
bool FElectraProtronCacheMatchOrderTest::RunTest(const FString& Parameters)
{
	// The request overlaps frame 1 and frame 2 by half a frame each.
	struct FCase
	{
		bool bReverse;
		bool bFirstMatch;
		int32 Expected;
		const TCHAR* Name;
	};
	const FCase Cases[] = {
		{ false, false, 2, TEXT("forward, last match") },
		{ false, true, 1, TEXT("forward, first match") },
		{ true, false, 1, TEXT("reverse, last match") },
		{ true, true, 2, TEXT("reverse, first match") },
	};
	for (const FCase& Case : Cases)
	{
		FProtronVideoCache Cache;
		SetupCache(Cache, 8, 8, 10, FrameList(0, 4));
		TSharedPtr<IMediaTextureSample, ESPMode::ThreadSafe> Frame;
		const FProtronVideoCache::EGetResult Result = Cache.GetFrame(Frame, Request(1.5, 2.5), false, Case.bReverse, Case.bFirstMatch);
		TestEqual(FString::Printf(TEXT("%s: hit"), Case.Name), Result, FProtronVideoCache::EGetResult::Hit);
		TestTrue(FString::Printf(TEXT("%s: frame %d"), Case.Name, Case.Expected), Frame.IsValid() && Frame->GetTime().GetTime() == FrameTime(Case.Expected));
	}
	// A larger overlap wins over the order.
	FProtronVideoCache Cache;
	SetupCache(Cache, 8, 8, 10, FrameList(0, 4));
	TSharedPtr<IMediaTextureSample, ESPMode::ThreadSafe> Frame;
	Cache.GetFrame(Frame, Request(1.2, 2.4), false, false, true);
	TestTrue(TEXT("frame with the larger overlap is returned"), Frame.IsValid() && Frame->GetTime().GetTime() == FrameTime(1));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCacheForwardEvictionTest, "Media.Electra.Contract.ProtronCache.ForwardPlayEvictsOldFrames", ProtronCacheTestFlags)
bool FElectraProtronCacheForwardEvictionTest::RunTest(const FString& Parameters)
{
	FProtronVideoCache Cache;
	SetupCache(Cache, 8, 8, 20, FrameList(0, 19));
	TSharedPtr<IMediaTextureSample, ESPMode::ThreadSafe> Frame;
	TestEqual(TEXT("hit"), Cache.GetFrame(Frame, Request(15.0, 16.0), false, false, false), FProtronVideoCache::EGetResult::Hit);
	TestEqual(TEXT("eight frames behind the read position are kept"), CachedFrames(Cache, 20), FString(TEXT("7-19")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCacheReverseEvictionTest, "Media.Electra.Contract.ProtronCache.ReversePlayEvictsLaterFrames", ProtronCacheTestFlags)
bool FElectraProtronCacheReverseEvictionTest::RunTest(const FString& Parameters)
{
	FProtronVideoCache Cache;
	SetupCache(Cache, 8, 8, 20, FrameList(0, 19));
	TSharedPtr<IMediaTextureSample, ESPMode::ThreadSafe> Frame;
	TestEqual(TEXT("hit"), Cache.GetFrame(Frame, Request(4.0, 5.0), false, true, false), FProtronVideoCache::EGetResult::Hit);
	TestEqual(TEXT("eight frames after the read position are kept"), CachedFrames(Cache, 20), FString(TEXT("0-12")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCacheLoopEvictionTest, "Media.Electra.Contract.ProtronCache.LoopingEvictsAcrossTheWrap", ProtronCacheTestFlags)
bool FElectraProtronCacheLoopEvictionTest::RunTest(const FString& Parameters)
{
	TSharedPtr<IMediaTextureSample, ESPMode::ThreadSafe> Frame;
	{
		// Forward: frames before the read position continue at the end of the movie.
		FProtronVideoCache Cache;
		TArray<int32> Frames = FrameList(0, 12);
		Frames.Append(FrameList(36, 39));
		SetupCache(Cache, 8, 8, 40, Frames);
		TestEqual(TEXT("forward hit"), Cache.GetFrame(Frame, Request(12.0, 13.0), true, false, false), FProtronVideoCache::EGetResult::Hit);
		TestEqual(TEXT("forward: frames at the movie end and the oldest start frames are evicted"), CachedFrames(Cache, 40), FString(TEXT("4-12")));
	}
	{
		// Forward with fewer frames to evict than the wrap: only the oldest frames at the end of the movie go.
		FProtronVideoCache Cache;
		TArray<int32> Frames = FrameList(0, 5);
		Frames.Append(FrameList(30, 39));
		SetupCache(Cache, 8, 8, 40, Frames);
		TestEqual(TEXT("forward hit"), Cache.GetFrame(Frame, Request(3.0, 4.0), true, false, false), FProtronVideoCache::EGetResult::Hit);
		TestEqual(TEXT("forward: eight frames behind across the wrap are kept"), CachedFrames(Cache, 40), FString(TEXT("0-5,35-39")));
	}
	{
		// Reverse: frames after the read position continue at the start of the movie.
		FProtronVideoCache Cache;
		TArray<int32> Frames = FrameList(0, 3);
		Frames.Append(FrameList(27, 39));
		SetupCache(Cache, 8, 8, 40, Frames);
		TestEqual(TEXT("reverse hit"), Cache.GetFrame(Frame, Request(27.0, 28.0), true, true, false), FProtronVideoCache::EGetResult::Hit);
		TestEqual(TEXT("reverse: frames at the movie start and the latest end frames are evicted"), CachedFrames(Cache, 40), FString(TEXT("27-35")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCacheWholeMovieTest, "Media.Electra.Contract.ProtronCache.WholeMovieCachedIsNotEvictedWhenLooping", ProtronCacheTestFlags)
bool FElectraProtronCacheWholeMovieTest::RunTest(const FString& Parameters)
{
	TSharedPtr<IMediaTextureSample, ESPMode::ThreadSafe> Frame;
	{
		FProtronVideoCache Cache;
		SetupCache(Cache, 8, 8, 20, FrameList(0, 19));
		Cache.GetFrame(Frame, Request(10.0, 11.0), true, false, false);
		TestEqual(TEXT("looping: the whole movie stays cached"), CachedFrames(Cache, 20), FString(TEXT("0-19")));
	}
	{
		FProtronVideoCache Cache;
		SetupCache(Cache, 8, 8, 20, FrameList(0, 19));
		Cache.GetFrame(Frame, Request(10.0, 11.0), false, false, false);
		TestEqual(TEXT("not looping: frames more than eight behind are evicted"), CachedFrames(Cache, 20), FString(TEXT("2-19")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCacheWrapRequestTest, "Media.Electra.Contract.ProtronCache.RequestPastRangeEndWraps", ProtronCacheTestFlags)
bool FElectraProtronCacheWrapRequestTest::RunTest(const FString& Parameters)
{
	TSharedPtr<IMediaTextureSample, ESPMode::ThreadSafe> Frame;
	{
		FProtronVideoCache Cache;
		SetupCache(Cache, 8, 8, 10, FrameList(0, 9));
		TestEqual(TEXT("request after the end wraps"), Cache.GetFrame(Frame, Request(10.2, 10.8), true, false, false), FProtronVideoCache::EGetResult::Hit);
		if (TestTrue(TEXT("frame returned"), Frame.IsValid()))
		{
			TestEqual(TEXT("wrapped to frame 0"), Frame->GetTime().GetTime(), FrameTime(0));
			TestEqual(TEXT("loop index advanced"), Frame->GetTime().GetLoopIndex(), 1);
		}
	}
	{
		FProtronVideoCache Cache;
		SetupCache(Cache, 8, 8, 10, FrameList(0, 9));
		Cache.GetFrame(Frame, Request(9.5, 10.5), true, false, false);
		TestTrue(TEXT("last match across the wrap is the first frame of the next loop"), Frame.IsValid() && Frame->GetTime().GetTime() == FrameTime(0) && Frame->GetTime().GetLoopIndex() == 1);
	}
	{
		FProtronVideoCache Cache;
		SetupCache(Cache, 8, 8, 10, FrameList(0, 9));
		Cache.GetFrame(Frame, Request(9.5, 10.5), true, false, true);
		TestTrue(TEXT("first match across the wrap is the last frame of this loop"), Frame.IsValid() && Frame->GetTime().GetTime() == FrameTime(9) && Frame->GetTime().GetLoopIndex() == 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraProtronCacheRangeTrimTest, "Media.Electra.Contract.ProtronCache.PlaybackRangeAndSeekTrimFrames", ProtronCacheTestFlags)
bool FElectraProtronCacheRangeTrimTest::RunTest(const FString& Parameters)
{
	{
		FProtronVideoCache Cache;
		SetupCache(Cache, 8, 8, 10, FrameList(0, 9));
		Cache.SetPlaybackRange(TRange<FTimespan>(FrameTime(3), FrameTime(6)));
		TestFalse(TEXT("frame before the range removed"), Cache.Contains(FrameTime(2)));
		TestTrue(TEXT("first frame of the range kept"), Cache.Contains(FrameTime(3)));
		TestTrue(TEXT("last frame of the range kept"), Cache.Contains(FrameTime(5)));
		TestFalse(TEXT("frames after the range removed"), Cache.Contains(FrameTime(7)));
	}
	{
		FProtronVideoCache Cache;
		SetupCache(Cache, 8, 8, 10, FrameList(0, 4));
		Cache.SeekIssuedTo(FrameTime(2.5));
		TestEqual(TEXT("seek into the cache keeps the frames"), CachedFrames(Cache, 10), FString(TEXT("0-4")));
		TestTrue(TEXT("read position reset by the seek"), Cache.CanAccept(FrameTime(9)));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
