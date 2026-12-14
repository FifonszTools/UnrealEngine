// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "SpeedTreeWind.h"
#include "TestHarness.h"
#include "UObject/ObjectVersion.h"

namespace UE::RenderAssets::Tests
{

// A static mesh imported from SpeedTree saves and cooks its wind with operator<<, so these bytes are in packages.
// The expected sizes are counted from the stream's fields, not taken from a run:
// - 333 floats: 4 response/anchor settings, 10 oscillation curves of 10, global height (2) and 2 curves of 10,
//   2 branch levels of 3 curves and 3 floats, 2 leaf groups of 5 curves and 6 floats, frond curve and 2 floats,
//   10 rolling floats (wind v7 and later) and 7 gust floats.
// - 28 options, each a bool, which FArchive writes as 4 bytes.
// - The branch anchor as an FVector (3 doubles since large world coordinates) and the max branch length.
// Before wind v7 the stream has 4 discarded rolling floats instead of the 10, 4 discarded options and no ROLLING option,
// and before large world coordinates the FVector is 3 floats.
static constexpr int32 NumFloats = 333;
static constexpr int32 OptionsOffset = NumFloats * 4;
static constexpr int32 CurrentSize = OptionsOffset + FSpeedTreeWind::NUM_WIND_OPTIONS * 4 + 3 * 8 + 4;
static constexpr int32 PreV7Size = (NumFloats - 10 + 4) * 4 + (FSpeedTreeWind::NUM_WIND_OPTIONS - 1 + 4) * 4 + 3 * 4 + 4;

template <typename T>
static T ReadAt(const TArray<uint8>& Bytes, int32 Offset)
{
	T Value;
	FMemory::Memcpy(&Value, Bytes.GetData() + Offset, sizeof(T));
	return Value;
}

// Every float of the params gets its own value, so a stream with two fields swapped differs from the expected one
static FSpeedTreeWind MakeWind()
{
	static_assert(sizeof(FSpeedTreeWind::SParams) == NumFloats * sizeof(float), "SParams holds only the serialized floats");

	FSpeedTreeWind::SParams Params;
	for (int32 FloatIndex = 0; FloatIndex < NumFloats; ++FloatIndex)
	{
		const float Value = 1000.0f + FloatIndex;
		FMemory::Memcpy(reinterpret_cast<uint8*>(&Params) + FloatIndex * sizeof(float), &Value, sizeof(float));
	}
	Params.m_fStrengthResponse = 1.5f;
	Params.m_fDirectionResponse = 2.5f;
	Params.m_afFrequencies[FSpeedTreeWind::OSC_FROND_RIPPLE][9] = 3.25f;
	Params.m_asLeaf[1].m_fLeewardScalar = 4.75f;
	Params.m_fRollingNoiseSize = 5.5f;
	Params.m_fGustFallScalar = 6.5f;

	FSpeedTreeWind Wind;
	Wind.SetParams(Params);
	for (int32 OptionIndex = 0; OptionIndex < FSpeedTreeWind::NUM_WIND_OPTIONS; ++OptionIndex)
	{
		Wind.SetOption((FSpeedTreeWind::EOptions)OptionIndex, OptionIndex % 3 == 1);
	}
	Wind.SetOption(FSpeedTreeWind::GLOBAL_WIND, true);
	Wind.SetOption(FSpeedTreeWind::ROLLING, true);
	Wind.SetTreeValues(FVector(1.0, 2.0, 3.0), 7.0f);
	return Wind;
}

// The current stream, written field by field in its documented order, independent of operator<<
static TArray<uint8> WriteExpectedFields(const FSpeedTreeWind& Wind)
{
	const FSpeedTreeWind::SParams& P = Wind.GetParams();
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	auto Float = [&Writer](float Value) { Writer << Value; };
	auto Curve = [&Float](const float (&Points)[FSpeedTreeWind::NUM_WIND_POINTS_IN_CURVE]) { for (float Point : Points) { Float(Point); } };

	Float(P.m_fStrengthResponse);
	Float(P.m_fDirectionResponse);
	Float(P.m_fAnchorOffset);
	Float(P.m_fAnchorDistanceScale);
	for (const auto& Frequencies : P.m_afFrequencies)
	{
		Curve(Frequencies);
	}
	Float(P.m_fGlobalHeight);
	Float(P.m_fGlobalHeightExponent);
	Curve(P.m_afGlobalDistance);
	Curve(P.m_afGlobalDirectionAdherence);
	for (const FSpeedTreeWind::SBranchWindLevel& Branch : P.m_asBranch)
	{
		Curve(Branch.m_afDistance);
		Curve(Branch.m_afDirectionAdherence);
		Curve(Branch.m_afWhip);
		Float(Branch.m_fTurbulence);
		Float(Branch.m_fTwitch);
		Float(Branch.m_fTwitchFreqScale);
	}
	for (const FSpeedTreeWind::SWindGroup& Leaf : P.m_asLeaf)
	{
		Curve(Leaf.m_afRippleDistance);
		Curve(Leaf.m_afTumbleFlip);
		Curve(Leaf.m_afTumbleTwist);
		Curve(Leaf.m_afTumbleDirectionAdherence);
		Curve(Leaf.m_afTwitchThrow);
		Float(Leaf.m_fTwitchSharpness);
		Float(Leaf.m_fRollMaxScale);
		Float(Leaf.m_fRollMinScale);
		Float(Leaf.m_fRollSpeed);
		Float(Leaf.m_fRollSeparation);
		Float(Leaf.m_fLeewardScalar);
	}
	Curve(P.m_afFrondRippleDistance);
	Float(P.m_fFrondRippleTile);
	Float(P.m_fFrondRippleLightingScalar);
	Float(P.m_fRollingNoiseSize);
	Float(P.m_fRollingNoiseTwist);
	Float(P.m_fRollingNoiseTurbulence);
	Float(P.m_fRollingNoisePeriod);
	Float(P.m_fRollingNoiseSpeed);
	Float(P.m_fRollingBranchFieldMin);
	Float(P.m_fRollingBranchLightingAdjust);
	Float(P.m_fRollingBranchVerticalOffset);
	Float(P.m_fRollingLeafRippleMin);
	Float(P.m_fRollingLeafTumbleMin);
	Float(P.m_fGustFrequency);
	Float(P.m_fGustStrengthMin);
	Float(P.m_fGustStrengthMax);
	Float(P.m_fGustDurationMin);
	Float(P.m_fGustDurationMax);
	Float(P.m_fGustRiseScalar);
	Float(P.m_fGustFallScalar);

	// The options are written in enum order, each as a 4-byte bool
	for (int32 OptionIndex = 0; OptionIndex < FSpeedTreeWind::NUM_WIND_OPTIONS; ++OptionIndex)
	{
		uint32 Enabled = Wind.IsOptionEnabled((FSpeedTreeWind::EOptions)OptionIndex) ? 1 : 0;
		Writer << Enabled;
	}

	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		double Anchor = Wind.GetBranchAnchor()[Axis];
		Writer << Anchor;
	}
	Float(Wind.GetMaxBranchLength());
	return Bytes;
}

static TArray<uint8> Save(FSpeedTreeWind& Wind)
{
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	Writer << Wind;
	return Bytes;
}

static FSpeedTreeWind Load(const TArray<uint8>& Bytes, const FPackageFileVersion* Version = nullptr)
{
	FSpeedTreeWind Wind;
	FMemoryReader Reader(Bytes);
	if (Version)
	{
		Reader.SetUEVer(*Version);
	}
	Reader << Wind;
	CHECK(Reader.Tell() == Bytes.Num());
	return Wind;
}

TEST_CASE("RenderAssets::SpeedTreeWind::Bytes", "[RenderAssets][SpeedTreeWind]")
{
	FSpeedTreeWind Wind = MakeWind();
	const TArray<uint8> Bytes = Save(Wind);

	REQUIRE(Bytes.Num() == CurrentSize);
	CHECK(Bytes.Num() == 1472);

	// Every field, in order
	CHECK(Bytes == WriteExpectedFields(Wind));

	// One run per bit of the option index, so any two options differ in at least one run and a swap is caught
	for (int32 Bit = 0; (1 << Bit) < FSpeedTreeWind::NUM_WIND_OPTIONS; ++Bit)
	{
		FSpeedTreeWind BitWind = MakeWind();
		for (int32 OptionIndex = 0; OptionIndex < FSpeedTreeWind::NUM_WIND_OPTIONS; ++OptionIndex)
		{
			BitWind.SetOption((FSpeedTreeWind::EOptions)OptionIndex, ((OptionIndex >> Bit) & 1) != 0);
		}
		CHECK(Save(BitWind) == WriteExpectedFields(BitWind));
	}

	// And a few absolute positions, so the expected writer can't drift with the code
	CHECK(ReadAt<float>(Bytes, 0) == 1.5f);
	CHECK(ReadAt<float>(Bytes, 4) == 2.5f);
	CHECK(ReadAt<float>(Bytes, (4 + 10 * 10 - 1) * 4) == 3.25f);
	CHECK(ReadAt<float>(Bytes, (4 + 100 + 22 + 66 + 112 - 1) * 4) == 4.75f);
	CHECK(ReadAt<float>(Bytes, (4 + 100 + 22 + 66 + 112 + 12) * 4) == 5.5f);
	CHECK(ReadAt<float>(Bytes, OptionsOffset - 4) == 6.5f);
	CHECK(ReadAt<uint32>(Bytes, OptionsOffset) == 1);
	CHECK(ReadAt<uint32>(Bytes, OptionsOffset + 4) == 1);
	CHECK(ReadAt<uint32>(Bytes, OptionsOffset + 2 * 4) == 0);
	CHECK(ReadAt<uint32>(Bytes, OptionsOffset + (FSpeedTreeWind::NUM_WIND_OPTIONS - 1) * 4) == 1);

	// Branch anchor and max branch length close the stream
	const int32 AnchorOffset = OptionsOffset + FSpeedTreeWind::NUM_WIND_OPTIONS * 4;
	CHECK(ReadAt<double>(Bytes, AnchorOffset) == 1.0);
	CHECK(ReadAt<double>(Bytes, AnchorOffset + 8) == 2.0);
	CHECK(ReadAt<double>(Bytes, AnchorOffset + 16) == 3.0);
	CHECK(ReadAt<float>(Bytes, AnchorOffset + 24) == 7.0f);
}

TEST_CASE("RenderAssets::SpeedTreeWind::RoundTrip", "[RenderAssets][SpeedTreeWind]")
{
	FSpeedTreeWind Wind = MakeWind();
	const TArray<uint8> Bytes = Save(Wind);

	FSpeedTreeWind Loaded = Load(Bytes);
	CHECK(Loaded.GetParams().m_fStrengthResponse == 1.5f);
	CHECK(Loaded.GetParams().m_afFrequencies[FSpeedTreeWind::OSC_FROND_RIPPLE][9] == 3.25f);
	CHECK(Loaded.GetParams().m_fRollingNoiseSize == 5.5f);
	CHECK(Loaded.IsOptionEnabled(FSpeedTreeWind::GLOBAL_WIND));
	CHECK(Loaded.IsOptionEnabled(FSpeedTreeWind::ROLLING));
	CHECK_FALSE(Loaded.IsOptionEnabled(FSpeedTreeWind::LEAF_TUMBLE_2));
	CHECK(Loaded.GetBranchAnchor()[2] == 3.0f);
	CHECK(Loaded.GetMaxBranchLength() == 7.0f);

	CHECK(Save(Loaded) == Bytes);
}

TEST_CASE("RenderAssets::SpeedTreeWind::PreV7Load", "[RenderAssets][SpeedTreeWind]")
{
	// Packages saved before wind v7 (UE4) still load through this path. An archive can't write that version (an FVector
	// is only written as doubles), so the old stream is assembled here from the current one, in the old field order.
	FSpeedTreeWind Wind = MakeWind();
	const TArray<uint8> Current = Save(Wind);

	TArray<uint8> Old;
	auto AppendFrom = [&Old, &Current](int32 Offset, int32 NumBytes) { Old.Append(Current.GetData() + Offset, NumBytes); };
	auto AppendZeros = [&Old](int32 NumBytes) { Old.AddZeroed(NumBytes); };

	constexpr int32 BeforeOldRolling = 4 + 100 + 22 + 66;	// settings, oscillation, global, branches
	constexpr int32 LeafAndFrond = 112 + 12;
	AppendFrom(0, BeforeOldRolling * 4);
	AppendZeros(4 * 4);	// the 4 discarded pre-v7 rolling floats
	AppendFrom(BeforeOldRolling * 4, LeafAndFrond * 4);
	AppendFrom((BeforeOldRolling + LeafAndFrond + 10) * 4, 7 * 4);	// gusts; the 10 v7 rolling floats aren't in the old stream

	// Options without ROLLING, with a discarded option after each of these
	const TArray<int32> SkipAfter = { FSpeedTreeWind::BRANCH_WHIP_1, FSpeedTreeWind::BRANCH_WHIP_2, FSpeedTreeWind::LEAF_TWITCH_1, FSpeedTreeWind::LEAF_TWITCH_2 };
	for (int32 OptionIndex = 0; OptionIndex < FSpeedTreeWind::ROLLING; ++OptionIndex)
	{
		AppendFrom(OptionsOffset + OptionIndex * 4, 4);
		if (SkipAfter.Contains(OptionIndex))
		{
			AppendZeros(4);
		}
	}

	// Branch anchor as 3 floats, then the max branch length
	const int32 AnchorOffset = OptionsOffset + FSpeedTreeWind::NUM_WIND_OPTIONS * 4;
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		const float Value = (float)ReadAt<double>(Current, AnchorOffset + Axis * 8);
		Old.Append((const uint8*)&Value, 4);
	}
	AppendFrom(AnchorOffset + 24, 4);

	REQUIRE(Old.Num() == PreV7Size);
	CHECK(Old.Num() == 1448);

	const FPackageFileVersion Version = FPackageFileVersion::CreateUE4Version(EUnrealEngineObjectUE4Version(VER_UE4_SPEEDTREE_WIND_V7 - 1));
	FSpeedTreeWind Loaded = Load(Old, &Version);
	CHECK(Loaded.GetParams().m_fStrengthResponse == 1.5f);
	CHECK(Loaded.GetParams().m_afFrequencies[FSpeedTreeWind::OSC_FROND_RIPPLE][9] == 3.25f);
	CHECK(Loaded.GetParams().m_asLeaf[1].m_fLeewardScalar == 4.75f);
	CHECK(Loaded.GetParams().m_fGustFallScalar == 6.5f);
	CHECK(Loaded.IsOptionEnabled(FSpeedTreeWind::GLOBAL_WIND));
	CHECK_FALSE(Loaded.IsOptionEnabled(FSpeedTreeWind::LEAF_OCCLUSION_2));
	CHECK(Loaded.GetBranchAnchor()[1] == 2.0f);
	CHECK(Loaded.GetMaxBranchLength() == 7.0f);
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
