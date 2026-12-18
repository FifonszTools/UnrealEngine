// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Cache/AudioCachedMessageChunk.h"
#include "Cache/AudioInsightsCacheManager.h"
#include "Cache/IAudioCachedMessage.h"
#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::Audio::Insights::CacheManagerTestsPrivate
{
	const FName MessageA = "AudioInsightsCacheTestA";
	const FName MessageB = "AudioInsightsCacheTestB";

	// Two of these fill a 1 MB chunk
	constexpr uint32 HalfChunkSize = 512u * 1024u;
	constexpr uint32 SmallSize = 64u;

	// Cacheable message with a size set by the test.
	// The event-context constructor only satisfies TIsCacheableMessage and is never called.
	struct FTestCacheMessage final : public IAudioCachedMessage
	{
		FTestCacheMessage(const FName InName, const double InTimestamp, const uint32 InSize, const uint64 InId)
			: Name(InName)
			, Size(InSize)
			, Id(InId)
		{
			Timestamp = InTimestamp;
		}

		FTestCacheMessage(const Trace::IAnalyzer::FOnEventContext& InContext)
		{
		}

		virtual uint32 GetSizeOf() const override { return Size; }
		virtual uint64 GetID() const override { return Id; }
		virtual const FName GetMessageName() const override { return Name; }

		FName Name;
		uint32 Size = 0u;
		uint64 Id = 0u;
	};

	void AddMessage(FAudioInsightsCacheManager& OutCacheManager, const FName InName, const double InTimestamp, const uint32 InSize, const uint64 InId = 0u)
	{
		OutCacheManager.AddMessageToCache(MakeShared<FTestCacheMessage>(InName, InTimestamp, InSize, InId));
	}

	// Messages enter the cache through the core ticker, so flush it the way a frame would.
	void FlushCache()
	{
		FTSTicker::GetCoreTicker().Tick(0.0f);
	}

	TOptional<double> FindTimestamp(const FAudioInsightsCacheManager& InCacheManager, const FName InName, const double InQueryTime)
	{
		const FTestCacheMessage* const Message = InCacheManager.FindClosestMessage<FTestCacheMessage>(InName, InQueryTime);
		if (Message == nullptr)
		{
			return NullOpt;
		}

		return Message->Timestamp;
	}

	TArray<double> CollectTimestamps(const FAudioInsightsCacheManager& InCacheManager, const FName InName)
	{
		TArray<double> Timestamps;
		InCacheManager.IterateOverAll<FTestCacheMessage>(InName, [&Timestamps](const FTestCacheMessage& InMessage)
		{
			Timestamps.Add(InMessage.Timestamp);
		});

		return Timestamps;
	}

	// Chunk 0 holds A@1 and A@2, chunk 1 holds A@3
	void AddTwoChunks(FAudioInsightsCacheManager& OutCacheManager)
	{
		AddMessage(OutCacheManager, MessageA, 1.0, HalfChunkSize);
		AddMessage(OutCacheManager, MessageA, 2.0, HalfChunkSize);
		AddMessage(OutCacheManager, MessageA, 3.0, HalfChunkSize);

		FlushCache();
	}
} // namespace UE::Audio::Insights::CacheManagerTestsPrivate


BEGIN_DEFINE_SPEC(FAudioInsightsCacheManagerSpec, "Audio.Insights.CacheManager", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	void TestFoundAt(const TCHAR* InWhat, const UE::Audio::Insights::FAudioInsightsCacheManager& InCacheManager, const FName InName, const double InQueryTime, const double InExpectedTimestamp);
	void TestNotFound(const TCHAR* InWhat, const UE::Audio::Insights::FAudioInsightsCacheManager& InCacheManager, const FName InName, const double InQueryTime);
END_DEFINE_SPEC(FAudioInsightsCacheManagerSpec)

void FAudioInsightsCacheManagerSpec::TestFoundAt(const TCHAR* InWhat, const UE::Audio::Insights::FAudioInsightsCacheManager& InCacheManager, const FName InName, const double InQueryTime, const double InExpectedTimestamp)
{
	const TOptional<double> Found = UE::Audio::Insights::CacheManagerTestsPrivate::FindTimestamp(InCacheManager, InName, InQueryTime);
	if (TestTrue(InWhat, Found.IsSet()))
	{
		TestEqual(InWhat, Found.GetValue(), InExpectedTimestamp);
	}
}

void FAudioInsightsCacheManagerSpec::TestNotFound(const TCHAR* InWhat, const UE::Audio::Insights::FAudioInsightsCacheManager& InCacheManager, const FName InName, const double InQueryTime)
{
	TestFalse(InWhat, UE::Audio::Insights::CacheManagerTestsPrivate::FindTimestamp(InCacheManager, InName, InQueryTime).IsSet());
}

void FAudioInsightsCacheManagerSpec::Define()
{
	using namespace UE::Audio::Insights;
	using namespace UE::Audio::Insights::CacheManagerTestsPrivate;

	Describe("point lookups", [this]()
	{
		It("return a chunk's last message at its timestamp", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddTwoChunks(CacheManager);

			TestEqual(TEXT("used chunks"), CacheManager.GetNumUsedChunks(), 2u);
			TestFoundAt(TEXT("chunk 0 last message"), CacheManager, MessageA, 2.0, 2.0);
		});

		It("return the newest message at the cache end", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddTwoChunks(CacheManager);

			TestEqual(TEXT("cache end"), CacheManager.GetCacheEndTimeStamp(), 3.0);
			TestFoundAt(TEXT("cache end"), CacheManager, MessageA, CacheManager.GetCacheEndTimeStamp(), 3.0);
		});

		It("return the earlier chunk's message in the gap between chunks", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddTwoChunks(CacheManager);

			TestFoundAt(TEXT("gap"), CacheManager, MessageA, 2.5, 2.0);
		});

		It("return the earlier message between two messages in one chunk", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddMessage(CacheManager, MessageA, 1.0, SmallSize);
			AddMessage(CacheManager, MessageA, 2.0, SmallSize);

			FlushCache();

			TestFoundAt(TEXT("between messages, nearer the later one"), CacheManager, MessageA, 1.8, 1.0);
		});

		It("return nothing outside the cache", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddTwoChunks(CacheManager);

			TestNotFound(TEXT("before cache start"), CacheManager, MessageA, 0.5);
			TestNotFound(TEXT("after cache end"), CacheManager, MessageA, 3.5);
		});
	});

	Describe("late messages", [this]()
	{
		It("go to the earlier chunk they belong to after a rollover", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddMessage(CacheManager, MessageA, 1.0, HalfChunkSize);
			AddMessage(CacheManager, MessageA, 3.0, HalfChunkSize);
			AddMessage(CacheManager, MessageA, 4.0, HalfChunkSize);
			AddMessage(CacheManager, MessageB, 2.5, SmallSize);

			FlushCache();

			TestEqual(TEXT("used chunks"), CacheManager.GetNumUsedChunks(), 2u);
			TestEqual(TEXT("cache end"), CacheManager.GetCacheEndTimeStamp(), 4.0);

			const FAudioCachedMessageChunk* const NewestChunk = CacheManager.GetChunk(1u);
			if (TestNotNull(TEXT("chunk 1"), NewestChunk))
			{
				TestEqual(TEXT("chunk 1 start"), NewestChunk->GetChunkTimeRangeStart(), 4.0);
			}

			TestFoundAt(TEXT("late message"), CacheManager, MessageB, 2.5, 2.5);
			TestFoundAt(TEXT("late message from the gap"), CacheManager, MessageB, 3.5, 2.5);
			TestEqual(TEXT("iterated late messages"), CollectTimestamps(CacheManager, MessageB), TArray<double>{ 2.5 });
		});

		It("are kept when the earlier chunk holds a newer message of their type", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddMessage(CacheManager, MessageA, 1.0, HalfChunkSize);
			AddMessage(CacheManager, MessageA, 3.0, HalfChunkSize);
			AddMessage(CacheManager, MessageB, 4.0, SmallSize);
			AddMessage(CacheManager, MessageA, 2.5, SmallSize);

			FlushCache();

			TestEqual(TEXT("used chunks"), CacheManager.GetNumUsedChunks(), 2u);
			TestFoundAt(TEXT("late message"), CacheManager, MessageA, 2.5, 2.5);
			TestFoundAt(TEXT("newer message"), CacheManager, MessageA, 3.0, 3.0);
			TestEqual(TEXT("iterated messages"), CollectTimestamps(CacheManager, MessageA), TArray<double>{ 1.0, 2.5, 3.0 });
		});

		It("stay in a full write chunk without rolling over", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddMessage(CacheManager, MessageA, 1.0, HalfChunkSize);
			AddMessage(CacheManager, MessageA, 3.0, HalfChunkSize);
			AddMessage(CacheManager, MessageB, 2.0, SmallSize);

			FlushCache();

			TestEqual(TEXT("used chunks after late message"), CacheManager.GetNumUsedChunks(), 1u);
			TestFoundAt(TEXT("late message"), CacheManager, MessageB, 2.0, 2.0);

			AddMessage(CacheManager, MessageA, 4.0, SmallSize);

			FlushCache();

			TestEqual(TEXT("used chunks after in-order message"), CacheManager.GetNumUsedChunks(), 2u);

			const FAudioCachedMessageChunk* const NewestChunk = CacheManager.GetChunk(1u);
			if (TestNotNull(TEXT("chunk 1"), NewestChunk))
			{
				TestEqual(TEXT("chunk 1 start"), NewestChunk->GetChunkTimeRangeStart(), 4.0);
			}
		});

		It("are dropped when older than the cache", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddMessage(CacheManager, MessageA, 5.0, SmallSize);
			AddMessage(CacheManager, MessageB, 4.0, SmallSize);

			FlushCache();

			TestEqual(TEXT("cache start"), CacheManager.GetCacheStartTimeStamp(), 5.0);
			TestNotFound(TEXT("lookup at the dropped message"), CacheManager, MessageB, 4.0);
			TestEqual(TEXT("iterated dropped messages"), CollectTimestamps(CacheManager, MessageB).Num(), 0);
		});
	});

	Describe("same-type order", [this]()
	{
		It("keeps messages with equal timestamps", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddMessage(CacheManager, MessageA, 1.0, SmallSize, 1u);
			AddMessage(CacheManager, MessageA, 1.0, SmallSize, 2u);

			FlushCache();

			TestEqual(TEXT("iterated messages"), CollectTimestamps(CacheManager, MessageA).Num(), 2);
		});

		It("inserts a message older than the last one of its type in time order", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddMessage(CacheManager, MessageA, 1.0, SmallSize);
			AddMessage(CacheManager, MessageA, 2.0, SmallSize);
			AddMessage(CacheManager, MessageA, 1.5, SmallSize);

			FlushCache();

			TestEqual(TEXT("iterated messages"), CollectTimestamps(CacheManager, MessageA), TArray<double>{ 1.0, 1.5, 2.0 });
			TestFoundAt(TEXT("inserted message"), CacheManager, MessageA, 1.8, 1.5);
		});

		It("inserts a late message after earlier arrivals with the same timestamp", [this]()
		{
			FAudioInsightsCacheManager CacheManager;
			AddMessage(CacheManager, MessageA, 1.0, SmallSize, 1u);
			AddMessage(CacheManager, MessageA, 2.0, SmallSize, 2u);
			AddMessage(CacheManager, MessageA, 1.0, SmallSize, 3u);

			FlushCache();

			const FTestCacheMessage* const Message = CacheManager.FindClosestMessage<FTestCacheMessage>(MessageA, 1.0);
			if (TestNotNull(TEXT("message at 1.0"), Message))
			{
				TestEqual(TEXT("newest arrival at 1.0"), Message->GetID(), 3ull);
			}
		});
	});

	Describe("deletion check", [this]()
	{
		It("protects the oldest chunk and the gap after it", [this]()
		{
			FAudioInsightsCacheManager CacheManager;

			// Chunk k holds the messages at 10 + 2k and 11 + 2k
			const uint32 NumMessages = CacheManager.GetNumChunks() * 2u;
			for (uint32 Index = 0u; Index < NumMessages; ++Index)
			{
				AddMessage(CacheManager, MessageA, 10.0 + static_cast<double>(Index), HalfChunkSize);
			}

			FlushCache();

			TestEqual(TEXT("cache full"), CacheManager.GetNumUsedChunks(), CacheManager.GetNumChunks());

			const TOptional<uint32> GapChunk = CacheManager.TryGetNumChunksFromStartForTimestamp(11.5);
			if (TestTrue(TEXT("gap after chunk 0 maps to a chunk"), GapChunk.IsSet()))
			{
				TestEqual(TEXT("gap after chunk 0 maps to chunk 0"), GapChunk.GetValue(), 0u);
			}

			TestTrue(TEXT("gap after chunk 0 is marked for deletion"), CacheManager.IsTimestampMarkedForDeletion(11.5));

			const TOptional<uint32> SecondChunk = CacheManager.TryGetNumChunksFromStartForTimestamp(12.5);
			if (TestTrue(TEXT("chunk 1 time maps to a chunk"), SecondChunk.IsSet()))
			{
				TestEqual(TEXT("chunk 1 time maps to chunk 1"), SecondChunk.GetValue(), 1u);
			}

			TestFalse(TEXT("chunk 1 time is not marked for deletion"), CacheManager.IsTimestampMarkedForDeletion(12.5));
		});

		It("protects the oldest chunk at a timestamp equal to its newest message", [this]()
		{
			FAudioInsightsCacheManager CacheManager;

			// A second message at 11 arrives when chunk 0 is full and ends at 11
			const uint32 NumMessages = CacheManager.GetNumChunks() * 2u;
			for (uint32 Index = 0u; Index < NumMessages; ++Index)
			{
				AddMessage(CacheManager, MessageA, 10.0 + static_cast<double>(Index), HalfChunkSize);
				if (Index == 1u)
				{
					AddMessage(CacheManager, MessageB, 11.0, SmallSize);
				}
			}

			FlushCache();

			TestEqual(TEXT("cache full"), CacheManager.GetNumUsedChunks(), CacheManager.GetNumChunks());

			const FAudioCachedMessageChunk* const SecondChunk = CacheManager.GetChunk(1u);
			if (TestNotNull(TEXT("chunk 1"), SecondChunk))
			{
				TestEqual(TEXT("chunk 1 start"), SecondChunk->GetChunkTimeRangeStart(), 12.0);
			}

			const TOptional<uint32> SharedTimeChunk = CacheManager.TryGetNumChunksFromStartForTimestamp(11.0);
			if (TestTrue(TEXT("time 11 maps to a chunk"), SharedTimeChunk.IsSet()))
			{
				TestEqual(TEXT("time 11 maps to chunk 0"), SharedTimeChunk.GetValue(), 0u);
			}

			TestTrue(TEXT("time 11 is marked for deletion"), CacheManager.IsTimestampMarkedForDeletion(11.0));
		});
	});

	Describe("ring wraparound", [this]()
	{
		It("maps times and routes late messages after the oldest chunk is overwritten", [this]()
		{
			FAudioInsightsCacheManager CacheManager;

			// One chunk more than the ring holds, so the newest chunk overwrites the one holding 10 and 11
			const uint32 NumChunks = CacheManager.GetNumChunks();
			const uint32 NumMessages = (NumChunks + 1u) * 2u;
			for (uint32 Index = 0u; Index < NumMessages; ++Index)
			{
				AddMessage(CacheManager, MessageA, 10.0 + static_cast<double>(Index), HalfChunkSize);
			}

			FlushCache();

			const double NewestChunkStart = 10.0 + static_cast<double>(NumChunks * 2u);

			TestEqual(TEXT("cache full"), CacheManager.GetNumUsedChunks(), NumChunks);
			TestEqual(TEXT("cache start"), CacheManager.GetCacheStartTimeStamp(), 12.0);
			TestEqual(TEXT("cache end"), CacheManager.GetCacheEndTimeStamp(), NewestChunkStart + 1.0);
			TestNotFound(TEXT("overwritten message"), CacheManager, MessageA, 11.0);
			TestFoundAt(TEXT("oldest message"), CacheManager, MessageA, 12.5, 12.0);
			TestFoundAt(TEXT("newest chunk"), CacheManager, MessageA, NewestChunkStart + 0.5, NewestChunkStart);

			const TOptional<uint32> OldestChunk = CacheManager.TryGetNumChunksFromStartForTimestamp(12.5);
			if (TestTrue(TEXT("oldest chunk time maps to a chunk"), OldestChunk.IsSet()))
			{
				TestEqual(TEXT("oldest chunk time maps to chunk 0"), OldestChunk.GetValue(), 0u);
			}

			const TOptional<uint32> NewestChunk = CacheManager.TryGetNumChunksFromStartForTimestamp(NewestChunkStart + 0.5);
			if (TestTrue(TEXT("newest chunk time maps to a chunk"), NewestChunk.IsSet()))
			{
				TestEqual(TEXT("newest chunk time maps to the last chunk"), NewestChunk.GetValue(), NumChunks - 1u);
			}

			// The chunk before the newest one holds the messages 2 and 1 seconds before NewestChunkStart
			const double LateTimestamp = NewestChunkStart - 1.5;
			AddMessage(CacheManager, MessageB, LateTimestamp, SmallSize);
			AddMessage(CacheManager, MessageB, 11.0, SmallSize);

			FlushCache();

			TestFoundAt(TEXT("late message"), CacheManager, MessageB, LateTimestamp, LateTimestamp);

			const FAudioCachedMessageChunk* const LateChunk = CacheManager.GetChunk(NumChunks - 2u);
			if (TestNotNull(TEXT("chunk before the newest"), LateChunk))
			{
				TestEqual(TEXT("chunk before the newest start"), LateChunk->GetChunkTimeRangeStart(), NewestChunkStart - 2.0);
			}

			TestEqual(TEXT("iterated late messages, the one older than the cache dropped"), CollectTimestamps(CacheManager, MessageB), TArray<double>{ LateTimestamp });
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
