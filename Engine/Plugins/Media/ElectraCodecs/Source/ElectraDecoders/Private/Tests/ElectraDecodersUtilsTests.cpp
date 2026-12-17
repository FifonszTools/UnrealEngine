// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "ElectraDecodersUtils.h"
#include "IElectraDecoderOutputAudio.h"
#include "Utils/AudioChannelMapper.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	Tests for the decoder utility helpers in ElectraDecodersUtils.h and for the audio channel mapper that uses
	its pointer helper. Pure logic only: no decoder is created and no media is decoded.
*/
namespace ElectraDecodersUtilsTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDecoderLimitsOrientationTest, "Media.ElectraCodecs.Contract.DecoderLimits.MaxDimensionsMatchBySizeAndZeroIsUnlimited", ElectraDecodersUtilsTests::TestFlags)
bool FElectraDecoderLimitsOrientationTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil;
	// ElectraDecodersUtils.h: "the two dimensions are matched by magnitude (larger-against-larger, smaller-against-smaller)
	// rather than positionally, so a portrait source is accepted against landscape-oriented limits and vice versa."
	TestFalse(TEXT("Landscape source equal to landscape limit is accepted"), ExceedsMaxDimensions(1920, 1080, 1920, 1080));
	TestFalse(TEXT("Portrait source within landscape limit is accepted"), ExceedsMaxDimensions(1080, 1920, 1920, 1080));
	TestFalse(TEXT("Landscape source within portrait limit is accepted"), ExceedsMaxDimensions(1920, 1080, 1080, 1920));
	TestFalse(TEXT("Smaller source is accepted"), ExceedsMaxDimensions(1280, 720, 1920, 1080));

	TestTrue(TEXT("Long side one pixel over the long limit is rejected"), ExceedsMaxDimensions(1921, 1080, 1920, 1080));
	TestTrue(TEXT("Portrait long side one pixel over the long limit is rejected"), ExceedsMaxDimensions(1080, 1921, 1920, 1080));
	TestTrue(TEXT("Short side one pixel over the short limit is rejected"), ExceedsMaxDimensions(1920, 1081, 1920, 1080));
	TestTrue(TEXT("Portrait short side one pixel over the short limit is rejected"), ExceedsMaxDimensions(1081, 1920, 1920, 1080));
	TestTrue(TEXT("Portrait short side over a portrait limit is rejected"), ExceedsMaxDimensions(1920, 1081, 1080, 1920));

	// A square limit caps both sides with the same value.
	TestTrue(TEXT("1920x1080 exceeds a 1088x1088 limit"), ExceedsMaxDimensions(1920, 1080, 1088, 1088));
	TestFalse(TEXT("1088x1000 fits a 1088x1088 limit"), ExceedsMaxDimensions(1088, 1000, 1088, 1088));

	// ElectraDecodersUtils.h: "A maximum of 0 means "no limit" for that dimension."
	TestFalse(TEXT("No limits accept a 16384x16384 source"), ExceedsMaxDimensions(16384, 16384, 0, 0));
	TestFalse(TEXT("No limits accept a 1x1 source"), ExceedsMaxDimensions(1, 1, 0, 0));
	// Values beyond 32 bits must not be truncated by the comparison.
	TestTrue(TEXT("A long side above 4G is still compared as 64 bit"), ExceedsMaxDimensions(0x100000000LL, 1080, 1920, 1080));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAudioChannelMapperReorderTest, "Media.ElectraCodecs.Contract.AudioChannelMapper.ReordersToResamplerLayoutAndSilencesMissing", ElectraDecodersUtilsTests::TestFlags)
bool FElectraAudioChannelMapperReorderTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	using EPos = IElectraDecoderAudioOutput::EChannelPosition;
	// AudioChannelMapper.h: maps channels "from some decoder-specific output order into the order expected by
	// FMediaAudioResampler" (stereo = L, R). A decoder that delivers R first must come out as L, R.
	FAudioChannelMapper::FSourceLayout Layout[2];
	Layout[0].ChannelPosition = EPos::R;
	Layout[1].ChannelPosition = EPos::L;
	FAudioChannelMapper Mapper;
	TestFalse(TEXT("Not initialized before Initialize"), Mapper.IsInitialized());
	if (!TestTrue(TEXT("Initialize succeeds"), Mapper.Initialize(2, TArrayView<const FAudioChannelMapper::FSourceLayout>(Layout, 2))))
	{
		return false;
	}
	TestTrue(TEXT("Initialized"), Mapper.IsInitialized());
	TestEqual(TEXT("Two target channels"), Mapper.GetNumTargetChannels(), 2);

	// Interleaved 16 bit input, 3 frames of (R, L).
	const uint16 Input[] = { 0x1001, 0x2001, 0x1002, 0x2002, 0x1003, 0x2003 };
	uint16 Output[6] = { 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff };
	Mapper.MapChannels(Output, sizeof(Output), Input, sizeof(Input), 3);
	const uint16 Expected[] = { 0x2001, 0x1001, 0x2002, 0x1002, 0x2003, 0x1003 };
	for(int32 i=0; i<6; ++i)
	{
		TestEqual(*FString::Printf(TEXT("Output sample %d is in L, R order"), i), (int32)Output[i], (int32)Expected[i]);
	}

	Mapper.Reset();
	TestFalse(TEXT("Reset clears the initialized state"), Mapper.IsInitialized());

	// AudioChannelMapper.h: "Channels that are not supported by UE will be ignored and are silent."
	// Source (Cs, R, L, LFE): Cs is not supported and is dropped. L, R, LFE only fit the 5.1 resampler layout
	// (L, R, C, LFE, Ls, Rs), so C, Ls and Rs are silent.
	FAudioChannelMapper::FSourceLayout Layout51[4];
	Layout51[0].ChannelPosition = EPos::Cs;
	Layout51[1].ChannelPosition = EPos::R;
	Layout51[2].ChannelPosition = EPos::L;
	Layout51[3].ChannelPosition = EPos::LFE;
	FAudioChannelMapper Mapper51;
	if (!TestTrue(TEXT("5.1 initialize succeeds"), Mapper51.Initialize(4, TArrayView<const FAudioChannelMapper::FSourceLayout>(Layout51, 4))))
	{
		return false;
	}
	if (!TestEqual(TEXT("Output uses the six channel 5.1 layout"), Mapper51.GetNumTargetChannels(), 6))
	{
		return false;
	}

	// Interleaved 32 bit input, 2 frames of (Cs, R, L, LFE).
	const uint32 Input51[] = { 0xC5000001u, 0x22000001u, 0x11000001u, 0x44000001u,
							 0xC5000002u, 0x22000002u, 0x11000002u, 0x44000002u };
	uint32 Output51[12];
	for(int32 i=0; i<12; ++i)
	{
		Output51[i] = 0xdeadbeefu;
	}
	Mapper51.MapChannels(Output51, sizeof(Output51), Input51, sizeof(Input51), 2);
	const uint32 Expected51[] = { 0x11000001u, 0x22000001u, 0u, 0x44000001u, 0u, 0u,
								0x11000002u, 0x22000002u, 0u, 0x44000002u, 0u, 0u };
	for(int32 i=0; i<12; ++i)
	{
		TestEqual(*FString::Printf(TEXT("Output sample %d (frame %d, channel %d)"), i, i / 6, i % 6), Output51[i], Expected51[i]);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
