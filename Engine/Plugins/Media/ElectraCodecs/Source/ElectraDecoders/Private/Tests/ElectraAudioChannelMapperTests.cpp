// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Timespan.h"
#include "Templates/SharedPointer.h"
#include "IElectraDecoderOutputAudio.h"
#include "Utils/AudioChannelMapper.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	Audio channel mapper tests. The mapper reorders interleaved decoder output into the channel order
	FMediaAudioResampler expects (mono, stereo, 3.0, quad, 5.0, 5.1, 6.1, 7.1), drops channels the
	resampler does not support and fills resampler channels that have no source with silence.
	Input samples are tagged with their frame and source channel so every output sample can be traced
	back to exactly one input sample. No decoder is created and no media is decoded.
*/
namespace ElectraAudioChannelMapperTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
	constexpr int32 NumFrames = 4;
	// Marks a resampler channel that has no source and must be silent.
	constexpr int32 Silent = -1;

	using FPos = IElectraDecoderAudioOutput::EChannelPosition;

	// Value of the input sample of a given frame and source channel. Never zero, so silence is detectable.
	uint32 TagFor(int32 BytesPerSample, int32 Frame, int32 SourceChannel)
	{
		return BytesPerSample == 2 ? (uint32)(((Frame + 1) << 8) | (SourceChannel + 1)) : (uint32)(((Frame + 1) << 16) | (SourceChannel + 1));
	}

	TArray<uint8> MakeInterleavedInput(int32 BytesPerSample, int32 NumSourceChannels)
	{
		TArray<uint8> Input;
		Input.SetNumZeroed(BytesPerSample * NumSourceChannels * NumFrames);
		for (int32 Frame = 0; Frame < NumFrames; ++Frame)
		{
			for (int32 Ch = 0; Ch < NumSourceChannels; ++Ch)
			{
				const int32 Offset = (Frame * NumSourceChannels + Ch) * BytesPerSample;
				const uint32 Tag = TagFor(BytesPerSample, Frame, Ch);
				if (BytesPerSample == 2)
				{
					const uint16 Tag16 = (uint16)Tag;
					FMemory::Memcpy(Input.GetData() + Offset, &Tag16, 2);
				}
				else
				{
					FMemory::Memcpy(Input.GetData() + Offset, &Tag, 4);
				}
			}
		}
		return Input;
	}

	uint32 ReadSample(const uint8* Data, int32 BytesPerSample)
	{
		if (BytesPerSample == 2)
		{
			uint16 Value16 = 0;
			FMemory::Memcpy(&Value16, Data, 2);
			return Value16;
		}
		uint32 Value32 = 0;
		FMemory::Memcpy(&Value32, Data, 4);
		return Value32;
	}

	// Maps a tagged interleaved input and checks the number of target channels and every output sample.
	// ExpectedSources[t] is the source channel index that output channel t must carry, or Silent.
	void CheckMapping(FAutomationTestBase& Test, const FString& What, const Electra::FAudioChannelMapper& Mapper, int32 BytesPerSample, int32 NumSourceChannels, const TArray<int32>& ExpectedSources)
	{
		const int32 NumTargets = Mapper.GetNumTargetChannels();
		if (!Test.TestEqual(*FString::Printf(TEXT("%s: number of resampler channels"), *What), NumTargets, ExpectedSources.Num()))
		{
			return;
		}
		const TArray<uint8> Input = MakeInterleavedInput(BytesPerSample, NumSourceChannels);
		TArray<uint8> Output;
		Output.Init(0xcd, BytesPerSample * NumTargets * NumFrames);
		Mapper.MapChannels(Output.GetData(), (uint32)Output.Num(), Input.GetData(), (uint32)Input.Num(), NumFrames);

		int32 NumWrong = 0;
		FString FirstWrong;
		for (int32 Frame = 0; Frame < NumFrames; ++Frame)
		{
			for (int32 Target = 0; Target < NumTargets; ++Target)
			{
				const uint32 Got = ReadSample(Output.GetData() + (Frame * NumTargets + Target) * BytesPerSample, BytesPerSample);
				const uint32 Want = ExpectedSources[Target] == Silent ? 0u : TagFor(BytesPerSample, Frame, ExpectedSources[Target]);
				if (Got != Want)
				{
					if (NumWrong++ == 0)
					{
						FirstWrong = FString::Printf(TEXT("frame %d channel %d: got 0x%x, expected 0x%x"), Frame, Target, Got, Want);
					}
				}
			}
		}
		Test.TestEqual(*FString::Printf(TEXT("%s: wrong output samples (first: %s)"), *What, *FirstWrong), NumWrong, 0);
	}

	// Decoder output block with fixed interleaved channel positions. The sample data is passed to MapChannels separately.
	class FFakeAudioOutput : public IElectraDecoderAudioOutput
	{
	public:
		FFakeAudioOutput(TArray<FPos> InPositions, ESampleFormat InFormat)
			: Positions(MoveTemp(InPositions)), Format(InFormat)
		{
		}
		FTimespan GetPTS() const override { return FTimespan::Zero(); }
		uint64 GetUserValue() const override { return 0; }
		int32 GetNumChannels() const override { return Positions.Num(); }
		int32 GetSampleRate() const override { return 48000; }
		int32 GetNumFrames() const override { return NumFrames; }
		bool IsInterleaved() const override { return true; }
		EChannelPosition GetChannelPosition(int32 InChannelNumber) const override { return Positions[InChannelNumber]; }
		ESampleFormat GetSampleFormat() const override { return Format; }
		int32 GetBytesPerSample() const override { return Format == ESampleFormat::Int16 ? 2 : 4; }
		int32 GetBytesPerFrame() const override { return GetBytesPerSample() * Positions.Num(); }
		const void* GetData(int32 InChannelNumber) const override { return nullptr; }
	private:
		TArray<FPos> Positions;
		ESampleFormat Format;
	};

	TSharedPtr<IElectraDecoderAudioOutput, ESPMode::ThreadSafe> MakeBlock(TArray<FPos> Positions, IElectraDecoderAudioOutput::ESampleFormat Format)
	{
		return MakeShared<FFakeAudioOutput, ESPMode::ThreadSafe>(MoveTemp(Positions), Format);
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAudioChannelMapperConfigurationTest, "Media.ElectraCodecs.Contract.AudioChannelMapper.ChannelConfigurationMapsToResamplerOrder", ElectraAudioChannelMapperTests::TestFlags)
bool FElectraAudioChannelMapperConfigurationTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAudioChannelMapperTests;

	struct FCase
	{
		uint32 Configuration;
		int32 NumSourceChannels;
		// Source channel per resampler channel (resampler order L, R, C, LFE, Ls, Rs, Lsr, Rsr for 8 channels).
		TArray<int32> ExpectedSources;
	};
	// Source orders are ISO/IEC 23001-8 Table 7 as listed in FAudioChannelMapper::Initialize(int32, uint32).
	const FCase Cases[] =
	{
		{ 1, 1, { 0 } },											// C: already resampler mono
		{ 2, 2, { 0, 1 } },											// L R: already resampler stereo
		{ 8, 2, { 0, 1 } },											// two unspecified channels are treated as L R
		{ 3, 3, { 1, 2, 0 } },										// C L R -> L R C
		{ 4, 4, { 1, 2, 0 } },										// C L R Cs: Cs is dropped
		{ 5, 5, { 1, 2, 0, 3, 4 } },								// C L R Ls Rs -> L R C Ls Rs
		{ 6, 6, { 1, 2, 0, 5, 3, 4 } },								// C L R Ls Rs LFE -> L R C LFE Ls Rs
		{ 7, 8, { 3, 4, 0, 7, 5, 6 } },								// C Lc Rc L R Ls Rs LFE: Lc Rc dropped, 5.1 remains
		{ 9, 3, { 0, 1 } },											// L R Cs: Cs dropped, stereo remains
		{ 10, 4, { 0, 1, 2, 3 } },									// L R Ls Rs: already resampler quad
		{ 11, 7, { 1, 2, 0, 6, 3, 4 } },							// C L R Ls Rs Cs LFE: Cs dropped, 5.1 remains
		{ 12, 8, { 1, 2, 0, 7, 3, 4, 5, 6 } },						// C L R Ls Rs Lsr Rsr LFE -> 7.1
		{ 13, 24, { 3, 4, 0, 10, Silent, Silent, 7, 8 } },			// 22.2: C L R LFE Lsr Rsr kept, needs 7.1 with silent Ls Rs
		{ 14, 8, { 1, 2, 0, 5, 3, 4 } },							// C L R Ls Rs LFE Lv Rv: heights dropped, 5.1 remains
	};

	for (int32 BytesPerSample : { 2, 4 })
	{
		for (const FCase& Case : Cases)
		{
			const FString What = FString::Printf(TEXT("configuration %u, %d bytes per sample"), Case.Configuration, BytesPerSample);
			Electra::FAudioChannelMapper Mapper;
			if (TestTrue(*FString::Printf(TEXT("%s: initializes"), *What), Mapper.Initialize(BytesPerSample, Case.Configuration)))
			{
				TestTrue(*FString::Printf(TEXT("%s: reports initialized"), *What), Mapper.IsInitialized());
				CheckMapping(*this, What, Mapper, BytesPerSample, Case.NumSourceChannels, Case.ExpectedSources);
			}
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAudioChannelMapperReservedConfigurationTest, "Media.ElectraCodecs.Contract.AudioChannelMapper.ReservedConfigurationClearsPreviousMapping", ElectraAudioChannelMapperTests::TestFlags)
bool FElectraAudioChannelMapperReservedConfigurationTest::RunTest(const FString& Parameters)
{
	// Configuration 0 means "defined elsewhere" and 15 is reserved in ISO/IEC 23001-8; neither has a layout here.
	for (uint32 Configuration : { 0u, 15u, 0xffffffffu })
	{
		Electra::FAudioChannelMapper Mapper;
		TestTrue(TEXT("stereo initializes first"), Mapper.Initialize(2, 2u));
		TestFalse(*FString::Printf(TEXT("configuration %u is rejected"), Configuration), Mapper.Initialize(2, Configuration));
		TestFalse(*FString::Printf(TEXT("configuration %u leaves the mapper uninitialized"), Configuration), Mapper.IsInitialized());
		TestEqual(*FString::Printf(TEXT("configuration %u drops the previous stereo mapping"), Configuration), Mapper.GetNumTargetChannels(), 0);
	}

	// A second successful Initialize replaces the earlier mapping instead of adding to it.
	Electra::FAudioChannelMapper Mapper;
	TestTrue(TEXT("22.2 initializes"), Mapper.Initialize(4, 13u));
	TestEqual(TEXT("22.2 maps to 7.1"), Mapper.GetNumTargetChannels(), 8);
	TestTrue(TEXT("mono initializes after 22.2"), Mapper.Initialize(2, 1u));
	ElectraAudioChannelMapperTests::CheckMapping(*this, TEXT("mono after 22.2"), Mapper, 2, 1, { 0 });
	Mapper.Reset();
	TestFalse(TEXT("Reset leaves the mapper uninitialized"), Mapper.IsInitialized());
	TestEqual(TEXT("Reset drops the mapping"), Mapper.GetNumTargetChannels(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAudioChannelMapperDecoderOutputTest, "Media.ElectraCodecs.Contract.AudioChannelMapper.DecoderOutputBlockLayouts", ElectraAudioChannelMapperTests::TestFlags)
bool FElectraAudioChannelMapperDecoderOutputTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAudioChannelMapperTests;
	using EFormat = IElectraDecoderAudioOutput::ESampleFormat;

	{
		// Float stereo in resampler order: direct copy with 4 byte samples.
		Electra::FAudioChannelMapper Mapper;
		TestTrue(TEXT("float L R initializes"), Mapper.Initialize(MakeBlock({ FPos::L, FPos::R }, EFormat::Float)));
		TestTrue(TEXT("float L R reports initialized"), Mapper.IsInitialized());
		CheckMapping(*this, TEXT("float L R"), Mapper, 4, 2, { 0, 1 });
	}
	{
		// Int16 C L R is reordered to L R C using the block's 2 byte sample size and frame stride.
		Electra::FAudioChannelMapper Mapper;
		TestTrue(TEXT("int16 C L R initializes"), Mapper.Initialize(MakeBlock({ FPos::C, FPos::L, FPos::R }, EFormat::Int16)));
		CheckMapping(*this, TEXT("int16 C L R"), Mapper, 2, 3, { 1, 2, 0 });
	}
	{
		// Only unspecified positions: nothing is known about them, so they pass through unchanged, even more than 8.
		TArray<FPos> Unspecified;
		TArray<int32> Identity;
		for (int32 i = 0; i < 10; ++i)
		{
			Unspecified.Add((FPos)((int32)FPos::Unspec0 + i));
			Identity.Add(i);
		}
		Electra::FAudioChannelMapper Mapper;
		TestTrue(TEXT("10 unspecified channels initialize"), Mapper.Initialize(MakeBlock(Unspecified, EFormat::Int16)));
		CheckMapping(*this, TEXT("10 unspecified channels"), Mapper, 2, 10, Identity);
	}
	{
		// One known channel among unspecified ones: the unspecified channel is dropped and L becomes stereo left.
		Electra::FAudioChannelMapper Mapper;
		TestTrue(TEXT("L Unspec0 initializes"), Mapper.Initialize(MakeBlock({ FPos::L, FPos::Unspec0 }, EFormat::Float)));
		CheckMapping(*this, TEXT("L Unspec0"), Mapper, 4, 2, { 0, Silent });
	}
	{
		// More than 8 channels with known positions: unsupported ones are dropped and 7.1 remains.
		Electra::FAudioChannelMapper Mapper;
		TestTrue(TEXT("9 channel block initializes"), Mapper.Initialize(MakeBlock({ FPos::C, FPos::L, FPos::R, FPos::Ls, FPos::Rs, FPos::Lsr, FPos::Rsr, FPos::LFE, FPos::Cs }, EFormat::Float)));
		CheckMapping(*this, TEXT("9 channel block"), Mapper, 4, 9, { 1, 2, 0, 7, 3, 4, 5, 6 });
	}
	{
		// No channel the resampler can use: Initialize fails and there is nothing to map.
		Electra::FAudioChannelMapper Mapper;
		TestFalse(TEXT("Cs Lw is rejected"), Mapper.Initialize(MakeBlock({ FPos::Cs, FPos::Lw }, EFormat::Int16)));
		TestEqual(TEXT("Cs Lw has no resampler channels"), Mapper.GetNumTargetChannels(), 0);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
