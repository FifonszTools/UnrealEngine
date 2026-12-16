// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutoRTFM.h"
#include "AutoRTFM/Testing.h"
#include "Catch2Includes.h"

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
}
