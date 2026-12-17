// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "HAL/PlatformProcess.h"
#include "Online/Trace/OnlineTracingLog.h"
#include "Online/Trace/Test/ScopedTestTraceProvider.h"
#include "Online/Trace/TraceNameRegistry.h"
#include "SpanTestUtils.h"
#include "TestHarness.h"

// The registry's caps, applied once: by Configure before the registry is first used, or never.

namespace UE::Online::Trace
{

namespace
{
	FTraceNameRegistryConfig MakeSmallConfig(const int32 MaxEntries, const int32 MaxBytes)
	{
		FTraceNameRegistryConfig Config;
		Config.SpanNames = { MaxEntries, MaxBytes };
		Config.EventNames = { MaxEntries + 1, MaxBytes + 1 };
		Config.AttributeKeys = { MaxEntries + 2, MaxBytes + 2 };
		Config.ErrorCodes = { MaxEntries + 3, MaxBytes + 3 };
		Config.ScopeNames = { MaxEntries + 4, MaxBytes + 4 };
		return Config;
	}

	void CheckCaps(const FTraceNameRegistry& Registry, const int32 MaxEntries, const int32 MaxBytes)
	{
		for (int32 Index = 0; Index < NumTraceNamePartitions; ++Index)
		{
			CAPTURE(Index);
			const ETraceNamePartition Partition = static_cast<ETraceNamePartition>(Index);
			CHECK(Registry.GetMaxEntries(Partition) == MaxEntries + Index);
			CHECK(Registry.GetMaxBytes(Partition) == MaxBytes + Index);
		}
	}
}

TEST_CASE("Registry holder - Configure makes the registry with the caps given, and Get returns it", "[OnlineTracing][Registry]")
{
	FTraceNameRegistryHolder Holder;
	CHECK_FALSE(Holder.IsMade());
	TestUtils::FScopedWarningCapture Warnings;
	CHECK(Holder.Configure(MakeSmallConfig(8, 256)));
	CHECK(Holder.IsMade());
	FTraceNameRegistry& Registry = Holder.Get();
	CHECK(&Holder.Get() == &Registry);
	CheckCaps(Registry, 8, 256);
	CHECK(Warnings.GetLines().Num() == 0);
}

TEST_CASE("Registry holder - Get makes the registry with the default caps when nothing configured it", "[OnlineTracing][Registry]")
{
	FTraceNameRegistryHolder Holder;
	const FTraceNameRegistry& Registry = Holder.Get();
	CHECK(Holder.IsMade());
	CHECK(&Holder.Get() == &Registry);
	const FTraceNameRegistryConfig Defaults;
	CHECK(Registry.GetMaxEntries(ETraceNamePartition::SpanName) == Defaults.SpanNames.MaxEntries);
	CHECK(Registry.GetMaxEntries(ETraceNamePartition::EventName) == Defaults.EventNames.MaxEntries);
	CHECK(Registry.GetMaxBytes(ETraceNamePartition::ScopeName) == Defaults.ScopeNames.MaxBytes);
}

TEST_CASE("Registry holder - Configure after Get changes nothing, returns false and logs one Warning", "[OnlineTracing][Registry]")
{
	FTraceNameRegistryHolder Holder;
	const FTraceNameRegistry& Registry = Holder.Get();
	const FTraceNameRegistryConfig Defaults;
	TestUtils::FScopedWarningCapture Warnings;
	CHECK_FALSE(Holder.Configure(MakeSmallConfig(8, 256)));
	CHECK(&Holder.Get() == &Registry);
	CHECK(Registry.GetMaxEntries(ETraceNamePartition::SpanName) == Defaults.SpanNames.MaxEntries);
	CHECK(Registry.GetMaxBytes(ETraceNamePartition::ScopeName) == Defaults.ScopeNames.MaxBytes);
	REQUIRE(Warnings.GetLines().Num() == 1);
	CHECK(Warnings.CountLinesWith(TEXT("[NameRegistry][caps_not_applied] MadeBy=[Get]")) == 1);
	CHECK(Warnings.GetCategories()[0] == LogOnlineTracing.GetCategoryName());
}

TEST_CASE("Registry holder - a second Configure changes nothing, returns false and logs one Warning", "[OnlineTracing][Registry]")
{
	FTraceNameRegistryHolder Holder;
	REQUIRE(Holder.Configure(MakeSmallConfig(8, 256)));
	const FTraceNameRegistry& Registry = Holder.Get();
	TestUtils::FScopedWarningCapture Warnings;
	CHECK_FALSE(Holder.Configure(MakeSmallConfig(16, 512)));
	CHECK(&Holder.Get() == &Registry);
	CheckCaps(Registry, 8, 256);
	REQUIRE(Warnings.GetLines().Num() == 1);
	CHECK(Warnings.CountLinesWith(TEXT("[NameRegistry][caps_not_applied] MadeBy=[Configure]")) == 1);
}

TEST_CASE("Registry - the process-wide registry, once Get made it, keeps its caps through Configure, which logs one Warning", "[OnlineTracing][Registry]")
{
	FTraceNameRegistry& Registry = FTraceNameRegistry::Get();
	const int32 MaxSpanNames = Registry.GetMaxEntries(ETraceNamePartition::SpanName);
	TestUtils::FScopedWarningCapture Warnings;
	CHECK_FALSE(FTraceNameRegistry::Configure(MakeSmallConfig(8, 256)));
	CHECK(&FTraceNameRegistry::Get() == &Registry);
	CHECK(Registry.GetMaxEntries(ETraceNamePartition::SpanName) == MaxSpanNames);
	CHECK(Warnings.GetLines().Num() == 1);
}

#if UE_ONLINE_TRACING_TEST_SEAMS
TEST_CASE("Registry holder - a registry a test holds is not the process-wide one, so it starts a new epoch under a provider", "[OnlineTracing][Registry]")
{
	FTraceNameRegistryHolder Holder;
	REQUIRE(Holder.Configure(MakeSmallConfig(8, 256)));
	FTraceNameRegistry& Registry = Holder.Get();
	REQUIRE(Registry.RegisterEventName("holder.event").IsValid());
	CHECK(&Registry != &FTraceNameRegistry::Get());
	const uint32 Epoch = Registry.GetEpoch();
	{
		Test::FScopedTestTraceProvider Provider;
		Registry.StartNewEpoch();
	}
	CHECK(Registry.GetEpoch() != Epoch);
	CHECK_FALSE(Registry.Find<ETraceNamePartition::EventName>("holder.event").IsValid());
}
#endif

TEST_CASE("Registry holder - Configure racing Get on other threads: every thread gets one registry, and its caps say who made it", "[OnlineTracing][Registry][Threads]")
{
	if (!FPlatformProcess::SupportsMultithreading())
	{
		SKIP("This platform runs no other threads.");
	}
	FTraceNameRegistryHolder Holder;
	constexpr int32 NumThreads = 4;
	FTraceNameRegistry* Seen[NumThreads] = {};
	bool bConfigured = false;
	TestUtils::FStartBarrier Barrier(NumThreads + 1);
	TestUtils::FScopedWarningCapture Warnings;
	{
		TArray<TestUtils::FJoinedThread> Threads;
		for (int32 ThreadIndex = 0; ThreadIndex < NumThreads; ++ThreadIndex)
		{
			Threads.Emplace([&Barrier, &Holder, &Seen, ThreadIndex]()
			{
				Barrier.Arrive();
				Seen[ThreadIndex] = &Holder.Get();
			});
		}
		Barrier.Arrive();
		bConfigured = Holder.Configure(MakeSmallConfig(8, 256));
		for (TestUtils::FJoinedThread& Thread : Threads)
		{
			Thread.Join();
		}
	}
	REQUIRE(Barrier.AllArrived());
	const FTraceNameRegistry& Registry = Holder.Get();
	for (const FTraceNameRegistry* const Pointer : Seen)
	{
		CHECK(Pointer == &Registry);
	}
	// The same number of checks either way, so the suite's assertion count does not depend on which thread won.
	if (bConfigured)
	{
		CHECK(Registry.GetMaxEntries(ETraceNamePartition::SpanName) == 8);
		CHECK(Registry.GetMaxBytes(ETraceNamePartition::ScopeName) == 256 + 4);
		CHECK(Warnings.GetLines().Num() == 0);
	}
	else
	{
		const FTraceNameRegistryConfig Defaults;
		CHECK(Registry.GetMaxEntries(ETraceNamePartition::SpanName) == Defaults.SpanNames.MaxEntries);
		REQUIRE(Warnings.GetLines().Num() == 1);
		CHECK(Warnings.CountLinesWith(TEXT("[NameRegistry][caps_not_applied] MadeBy=[Get]")) == 1);
	}
}

} // UE::Online::Trace
