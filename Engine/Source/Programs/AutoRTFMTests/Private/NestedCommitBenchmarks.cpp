// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutoRTFM.h"
#include "AutoRTFMTestUtils.h"
#include "AutoRTFM/Testing.h"
#include "Catch2Includes.h"
#include "MemoryStats.h"

#include <cstddef>
#include <cstring>
#include <vector>

namespace
{

// Each level writes NumWrites integers, then recurses. A stride greater
// than one prevents adjacent writes from coalescing.
void NestedWrites(int* Data, int Depth, int NumWrites, int Value, int Stride = 1)
{
	AutoRTFM::Transact([&]
	{
		int* const Level = Data + Depth * NumWrites * Stride;
		for (int I = 0; I < NumWrites; ++I)
		{
			Level[I * Stride] = Value;
		}
		if (Depth > 1)
		{
			NestedWrites(Data, Depth - 1, NumWrites, Value, Stride);
		}
	});
}

// Only the innermost level writes; the outer levels are empty pass-throughs.
void NestedInnermostWrites(int* Data, int Depth, int NumWrites, int Value, int Stride = 1)
{
	AutoRTFM::Transact([&]
	{
		if (Depth > 1)
		{
			NestedInnermostWrites(Data, Depth - 1, NumWrites, Value, Stride);
		}
		else
		{
			for (int I = 0; I < NumWrites; ++I)
			{
				Data[I * Stride] = Value;
			}
		}
	});
}

}  // anonymous namespace

TEST_CASE("Benchmarks.NestedCommit")
{
	std::vector<int> Data(64 * 1024);

#define NESTED_BENCH(LABEL, FN, DEPTH, WRITES, ITERS, STRIDE) \
	BENCHMARK(LABEL) \
	{ \
		for (int Index = 0; Index < ITERS; ++Index) \
		{ \
			FN(Data.data(), DEPTH, WRITES, Index, STRIDE); \
		} \
		return Data[0] + Data[WRITES * STRIDE]; \
	};

	NESTED_BENCH("Depth 2, 4 writes per level (x5000)", NestedWrites, 2, 4, 5000, 1)
	NESTED_BENCH("Depth 4, 4 writes per level (x2500)", NestedWrites, 4, 4, 2500, 1)
	NESTED_BENCH("Depth 8, 4 writes per level (x1250)", NestedWrites, 8, 4, 1250, 1)
	NESTED_BENCH("Depth 2, 256 writes per level (x200)", NestedWrites, 2, 256, 200, 1)
	NESTED_BENCH("Depth 4, 256 writes per level (x100)", NestedWrites, 4, 256, 100, 1)
	NESTED_BENCH("Depth 8, 256 writes per level (x50)", NestedWrites, 8, 256, 50, 1)
	NESTED_BENCH("Depth 4, 2048 writes per level (x10)", NestedWrites, 4, 2048, 10, 1)

	NESTED_BENCH("Depth 8, 4 writes innermost (x1250)", NestedInnermostWrites, 8, 4, 1250, 1)
	NESTED_BENCH("Depth 8, 1024 writes innermost (x20)", NestedInnermostWrites, 8, 1024, 20, 1)

	// Stride 2: one write-log record and one hit-set entry per write.
	NESTED_BENCH("Strided: Depth 2, 256 writes per level (x200)", NestedWrites, 2, 256, 200, 2)
	NESTED_BENCH("Strided: Depth 4, 256 writes per level (x100)", NestedWrites, 4, 256, 100, 2)
	NESTED_BENCH("Strided: Depth 8, 256 writes per level (x50)", NestedWrites, 8, 256, 50, 2)
	NESTED_BENCH("Strided: Depth 4, 2048 writes per level (x10)", NestedWrites, 4, 2048, 10, 2)

	NESTED_BENCH("Strided: Depth 8, 64 writes innermost (x200)", NestedInnermostWrites, 8, 64, 200, 2)
	NESTED_BENCH("Strided: Depth 8, 1024 writes innermost (x20)", NestedInnermostWrites, 8, 1024, 20, 2)
	NESTED_BENCH("Strided: Depth 4, 8192 writes innermost (x4)", NestedInnermostWrites, 4, 8192, 4, 2)
#undef NESTED_BENCH

	BENCHMARK("Loop(Nested(same 4 writes)) (10 x 1000)")
	{
		for (int Outer = 0; Outer < 10; ++Outer)
		{
			AutoRTFM::Transact([&]
			{
				for (int Index = 0; Index < 1000; ++Index)
				{
					AutoRTFM::Transact([&]
					{
						Data[0] = Index;
						Data[17] = Index;
						Data[33] = Index;
						Data[49] = Index;
					});
				}
			});
		}
		return Data[0];
	};

	// Nested transactions writing into memory allocated by the parent transaction.
	BENCHMARK("Nested writes to parent-allocated memory (256 ints x 100)")
	{
		int Result = 0;
		for (int Outer = 0; Outer < 100; ++Outer)
		{
			AutoRTFM::Transact([&]
			{
				int* const Fresh = new int[256];
				AutoRTFM::Transact([&]
				{
					for (int I = 0; I < 256; ++I)
					{
						Fresh[I] = I;
					}
				});
				Result += Fresh[255];
				delete[] Fresh;
			});
		}
		return Result;
	};

	// Adjacent sibling writes give the intermediate transaction a chance to
	// coalesce undo records before the outer transaction rolls them back.
	BENCHMARK("Adjacent sibling writes + outer abort (1024 x 3)")
	{
		for (int Outer = 0; Outer < 3; ++Outer)
		{
			AutoRTFM::Transact([&]
			{
				AutoRTFM::Transact([&]
				{
					for (int I = 0; I < 1024; ++I)
					{
						AutoRTFM::Transact([&]
						{
							Data[I] = Outer + I + 1;
						});
					}
				});
				AutoRTFM::AbortTransaction();
			});
		}
		return Data[0] + Data[1023];
	};

	// The outer transaction already covers the strided writes. Filtering those
	// records during commit leaves adjacent writes to the second buffer.
	std::vector<int> Drop(1024, 0);
	std::vector<int> Keep(512, 0);
	BENCHMARK("Alternating drops exposing adjacent survivors + outer abort (512 pairs x 10)")
	{
		for (int Outer = 0; Outer < 10; ++Outer)
		{
			AutoRTFM::Transact([&]
			{
				for (int I = 0; I < 512; ++I)
				{
					Drop[I * 2] = 1;
				}
				AutoRTFM::Transact([&]
				{
					AutoRTFM::Transact([&]
					{
						for (int I = 0; I < 512; ++I)
						{
							Drop[I * 2] = 2;
							Keep[I] = Outer + I + 1;
						}
					});
				});
				AutoRTFM::AbortTransaction();
			});
		}
		return Drop[0] + Keep[511];
	};

	// The child spills its hit set to the heap, but only its four heap writes
	// need to enter the parent's hit set. The parent's working set fits inline.
	BENCHMARK("Parent-stack-heavy child + small parent working set (128 stack x 25)")
	{
		int Result = 0;
		for (int Outer = 0; Outer < 25; ++Outer)
		{
			AutoRTFM::Transact([&]
			{
				int Local[256] = {};
				AutoRTFM::Transact([&]
				{
					for (int I = 0; I < 128; ++I)
					{
						Local[I * 2] = Outer + I;
					}
					for (int I = 0; I < 4; ++I)
					{
						Data[I * 2] = Outer + I;
					}
				});

				for (int I = 4; I < 28; ++I)
				{
					Data[I * 2] = Outer + I;
				}
				for (int Pass = 0; Pass < 8; ++Pass)
				{
					for (int I = 0; I < 28; ++I)
					{
						Data[I * 2] = Pass + I;
					}
				}
				Result += Local[0] + Local[254] + Data[54];
			});
		}
		return Result;
	};

	// Each child touches more addresses than the parent, but only one address
	// is new. The existing parent records already cover the other writes.
	BENCHMARK("Overlapping parent + 1 new write per child + outer abort (128 + 16 stages x 5)")
	{
		constexpr int BaseWrites = 128;
		constexpr int NumStages = 16;
		for (int Outer = 0; Outer < 5; ++Outer)
		{
			AutoRTFM::Transact([&]
			{
				for (int I = 0; I < BaseWrites; ++I)
				{
					Data[I * 2] = 1;
				}
				for (int Stage = 0; Stage < NumStages; ++Stage)
				{
					const int Count = BaseWrites + Stage + 1;
					AutoRTFM::Transact([&]
					{
						for (int I = 0; I < Count; ++I)
						{
							Data[I * 2] = Stage + 2;
						}
					});
				}
				AutoRTFM::AbortTransaction();
			});
		}
		return Data[0] + Data[(BaseWrites + NumStages - 1) * 2];
	};
}

namespace
{

void RunDepth8Siblings(int Depth, int* Small, std::byte* Large, int NumSiblings, size_t LargeWriteBytes, size_t& BaselineBytes, size_t& RetainedBytes)
{
	AutoRTFM::Transact([&]
	{
		if (Depth > 1)
		{
			RunDepth8Siblings(Depth - 1, Small, Large, NumSiblings, LargeWriteBytes, BaselineBytes, RetainedBytes);
		}
		else
		{
			AutoRTFM::Open([&] { BaselineBytes = AutoRTFM::FMemoryStats::GetTotalBytesAllocated(); });

			for (int S = 0; S < NumSiblings; ++S)
			{
				AutoRTFM::Transact([&]
				{
					int* const SmallBase = Small + S * 32;
					for (int I = 0; I < 16; ++I)
					{
						SmallBase[I * 2] = S + I + 1;
					}
					memset(Large + S * LargeWriteBytes, S + 1, LargeWriteBytes);
				});
			}

			AutoRTFM::Open([&] { RetainedBytes = AutoRTFM::FMemoryStats::GetTotalBytesAllocated(); });
		}
	});
}

}  // anonymous namespace

TEST_CASE("NestedCommit.MemoryBounds")
{
	AUTORTFM_SCOPED_DISABLE_RETRY();

	SECTION("Depth-8 siblings with inline writes plus 8 KiB memset do not strand blocks")
	{
		constexpr int NumSiblings = 16;
		constexpr size_t LargeWriteBytes = 8 * 1024;
		std::vector<int> Small(NumSiblings * 32, 0);
		std::vector<std::byte> Large(NumSiblings * LargeWriteBytes, std::byte{0});

		size_t BaselineBytes = 0;
		size_t RetainedBytes = 0;
		RunDepth8Siblings(8, Small.data(), Large.data(), NumSiblings, LargeWriteBytes, BaselineBytes, RetainedBytes);

		const size_t RetainedDelta = RetainedBytes > BaselineBytes ? RetainedBytes - BaselineBytes : 0;
		// Logical payload + records is ~134 KiB; geometric block growth stays well under 512 KiB,
		// whereas stranding a growing tail block per sibling explodes into tens of MiB.
		REQUIRE(RetainedDelta < 512 * 1024);
	}

	SECTION("Half-full sibling heap blocks do not accumulate excessive slack")
	{
		constexpr int NumSiblings = 32;
		constexpr int WritesPerSibling = 110;
		std::vector<int> Data(NumSiblings * WritesPerSibling * 2, 0);

		size_t BaselineBytes = 0;
		size_t RetainedBytes = 0;

		AutoRTFM::Transact([&]
		{
			AutoRTFM::Open([&] { BaselineBytes = AutoRTFM::FMemoryStats::GetTotalBytesAllocated(); });

			for (int S = 0; S < NumSiblings; ++S)
			{
				AutoRTFM::Transact([&]
				{
					int* const Base = Data.data() + S * WritesPerSibling * 2;
					for (int I = 0; I < WritesPerSibling; ++I)
					{
						Base[I * 2] = S + I + 1;
					}
				});
			}

			AutoRTFM::Open([&] { RetainedBytes = AutoRTFM::FMemoryStats::GetTotalBytesAllocated(); });
			AutoRTFM::AbortTransaction();
		});

		const size_t RetainedDelta = RetainedBytes > BaselineBytes ? RetainedBytes - BaselineBytes : 0;
		// Logical write-log payload + records is ~42 KiB (plus ~64 KiB hit-set at 8192 slots).
		// Splicing 32 half-full 2 KiB blocks adds >20 KiB of wasted write-log slack on top.
		REQUIRE(RetainedDelta < 256 * 1024);
		REQUIRE(Data[0] == 0);
	}

	SECTION("Parent-stack-heavy child does not leave a heap hit-set in parent")
	{
		std::vector<int> Data(16, 0);
		size_t BaselineBytes = 0;
		size_t RetainedBytes = 0;
		int CheckSum = 0;

		AutoRTFM::Transact([&]
		{
			int Local[256] = {};
			AutoRTFM::Open([&] { BaselineBytes = AutoRTFM::FMemoryStats::GetTotalBytesAllocated(); });

			AutoRTFM::Transact([&]
			{
				for (int I = 0; I < 128; ++I)
				{
					Local[I * 2] = I + 1;
				}
				for (int I = 0; I < 4; ++I)
				{
					Data[I * 2] = I + 1;
				}
			});

			AutoRTFM::Open([&] { RetainedBytes = AutoRTFM::FMemoryStats::GetTotalBytesAllocated(); });
			CheckSum = Local[0] + Local[254];
		});

		REQUIRE(CheckSum == 129);
		const size_t RetainedDelta = RetainedBytes > BaselineBytes ? RetainedBytes - BaselineBytes : 0;
		// Only 4 heap writes survive into the parent, so both its write log and hit-set stay inline.
		REQUIRE(RetainedDelta == 0);
	}
}
