// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Math/WeightedRandomSampler.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/TestHarnessAdapter.h"

// FWeightedRandomSampler is the base of the static and skeletal mesh area-weighted samplers. Their tables are serialized
// with every cooked mesh LOD, so the table layout and the serialized bytes must not change.

namespace UE::Core::WeightedRandomSamplerTests
{

struct FTestSampler : public FWeightedRandomSampler
{
	TArray<float> Weights;

	explicit FTestSampler(TArray<float> InWeights)
		: Weights(MoveTemp(InWeights))
	{
	}

	virtual float GetWeights(TArray<float>& OutWeights) override
	{
		OutWeights = Weights;
		float Sum = 0.0f;
		for (float Weight : Weights)
		{
			Sum += Weight;
		}
		return Sum;
	}
};

} // namespace UE::Core::WeightedRandomSamplerTests

// Catches a change to the table build that would change which entry a given pair of random values picks.
TEST_CASE_NAMED(FWeightedRandomSamplerTablesTest, "System::Core::Math::WeightedRandomSampler::Initialize builds the probability and alias tables", "[ApplicationContextMask][SmokeFilter]")
{
	using namespace UE::Core::WeightedRandomSamplerTests;

	FTestSampler Sampler({ 1.0f, 3.0f });
	Sampler.Initialize();

	CHECK(Sampler.GetTotalWeight() == 4.0f);
	REQUIRE(Sampler.GetNumEntries() == 2);
	CHECK(Sampler.GetProb()[0] == 0.5f);
	CHECK(Sampler.GetProb()[1] == 1.0f);
	CHECK(Sampler.GetAlias()[0] == 1);
	CHECK(Sampler.GetAlias()[1] == 1);

	// Entry 0 keeps half of its column; the other half goes to entry 1, so entry 1 is picked 3 times in 4.
	CHECK(Sampler.GetEntryIndex(0.1f, 0.25f) == 0);
	CHECK(Sampler.GetEntryIndex(0.1f, 0.75f) == 1);
	CHECK(Sampler.GetEntryIndex(0.9f, 0.99f) == 1);
}

// Catches alias-table bugs that two entries can't show (popping the wrong end of the work lists, carrying the wrong
// leftover into the large entry): with three entries the alias targets are not forced, and a zero weight must never be picked.
TEST_CASE_NAMED(FWeightedRandomSamplerDistributionTest, "System::Core::Math::WeightedRandomSampler::Three entries with a zero weight sample in proportion to their weights", "[ApplicationContextMask][SmokeFilter]")
{
	using namespace UE::Core::WeightedRandomSamplerTests;

	FTestSampler Sampler({ 0.0f, 1.0f, 3.0f });
	Sampler.Initialize();

	REQUIRE(Sampler.GetNumEntries() == 3);
	CHECK(Sampler.GetProb()[0] == 0.0f);
	CHECK(Sampler.GetProb()[1] == 0.75f);
	CHECK(Sampler.GetProb()[2] == 1.0f);
	CHECK(Sampler.GetAlias()[0] == 2);
	CHECK(Sampler.GetAlias()[1] == 2);
	CHECK(Sampler.GetAlias()[2] == 2);

	// A uniform grid over both random inputs gives exact counts: 0, 1 and 3 parts in 4.
	int32 Counts[3] = { 0, 0, 0 };
	constexpr int32 NumR0 = 30;
	constexpr int32 NumR1 = 40;
	for (int32 I = 0; I < NumR0; ++I)
	{
		for (int32 J = 0; J < NumR1; ++J)
		{
			const int32 Entry = Sampler.GetEntryIndex((float(I) + 0.5f) / float(NumR0), (float(J) + 0.5f) / float(NumR1));
			REQUIRE((Entry >= 0 && Entry < 3));
			++Counts[Entry];
		}
	}
	CHECK(Counts[0] == 0);
	CHECK(Counts[1] == NumR0 * NumR1 / 4);
	CHECK(Counts[2] == NumR0 * NumR1 * 3 / 4);
}

// Catches a divide by zero or an out-of-range alias for meshes whose sections have no area.
TEST_CASE_NAMED(FWeightedRandomSamplerEmptyTest, "System::Core::Math::WeightedRandomSampler::An empty or all-zero sampler", "[ApplicationContextMask][SmokeFilter]")
{
	using namespace UE::Core::WeightedRandomSamplerTests;

	FTestSampler Empty(TArray<float>{});
	Empty.Initialize();
	CHECK(Empty.GetNumEntries() == 0);
	CHECK(Empty.GetEntryIndex(0.5f, 0.5f) == INDEX_NONE);

	// All-zero weights must still give every entry a valid column that picks itself, never a stray alias.
	FTestSampler Zero({ 0.0f, 0.0f });
	Zero.Initialize();
	CHECK(Zero.GetTotalWeight() == 0.0f);
	REQUIRE(Zero.GetNumEntries() == 2);
	CHECK(Zero.GetProb()[0] == 1.0f);
	CHECK(Zero.GetProb()[1] == 1.0f);
	CHECK(Zero.GetAlias()[0] == 0);
	CHECK(Zero.GetAlias()[1] == 1);
}

// Catches a change to the serialized layout, which every cooked mesh LOD with sampling data depends on.
TEST_CASE_NAMED(FWeightedRandomSamplerSerializeTest, "System::Core::Math::WeightedRandomSampler::Serialize writes the probability and alias arrays then the total weight, and reads them back", "[ApplicationContextMask][SmokeFilter]")
{
	using namespace UE::Core::WeightedRandomSamplerTests;

	FTestSampler Sampler({ 1.0f, 3.0f });
	Sampler.Initialize();

	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	Sampler.Serialize(Writer);

	// Prob (count, then floats 0.5 and 1.0), Alias (count, then 1 and 1), then TotalWeight 4.0
	const TArray<uint8> Expected = {
		2, 0, 0, 0,
		0x00, 0x00, 0x00, 0x3F,
		0x00, 0x00, 0x80, 0x3F,
		2, 0, 0, 0,
		1, 0, 0, 0,
		1, 0, 0, 0,
		0x00, 0x00, 0x80, 0x40 };
	CHECK(Bytes == Expected);

	FTestSampler Loaded(TArray<float>{});
	FMemoryReader Reader(Bytes);
	Loaded.Serialize(Reader);
	CHECK(Loaded.GetTotalWeight() == 4.0f);
	REQUIRE(Loaded.GetNumEntries() == 2);
	CHECK(Loaded.GetProb()[0] == 0.5f);
	CHECK(Loaded.GetAlias()[0] == 1);
	CHECK(Loaded.GetEntryIndex(0.1f, 0.75f) == 1);
}

#endif // WITH_TESTS
