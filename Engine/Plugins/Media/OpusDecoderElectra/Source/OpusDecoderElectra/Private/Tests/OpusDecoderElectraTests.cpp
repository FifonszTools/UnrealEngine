// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "CodecTypeFormat.h"
#include "ElectraDecodersUtils.h"
#include "Features/IModularFeatures.h"
#include "IElectraCodecFactory.h"
#include "IElectraCodecFactoryModule.h"
#include "IElectraCodecRegistry.h"
#include "IElectraDecoder.h"
#include "IElectraDecoderFeaturesAndOptions.h"
#include "IElectraDecoderOutputAudio.h"
#include "Misc/Timespan.h"
#include "Misc/Variant.h"
#include "Templates/SharedPointer.h"

#include <type_traits>
#include "opus.h"

namespace OpusDecoderElectraTests
{
// Bitstreams produced once with the reference encoders (libvpx, libaom, libopus) from synthetic 16x16 or 18x14 images and a sine tone.

// OpusStereo20ms: 76 bytes
static const uint8 OpusStereo20ms[] =
{
	0x7c, 0x84, 0x7a, 0xb7, 0x0c, 0x79, 0x82, 0xda, 0x6d, 0x10, 0xf6, 0x04, 0x6c, 0x18, 0x57, 0x85,
	0x7d, 0xec, 0xbd, 0x8b, 0x00, 0x9c, 0x80, 0x3f, 0x64, 0xf1, 0x74, 0x97, 0x7f, 0xf7, 0x40, 0xfb,
	0x54, 0x2c, 0xaa, 0x36, 0x11, 0xf4, 0xc1, 0xd0, 0x46, 0x56, 0xa5, 0xf2, 0x40, 0xb0, 0x90, 0xc8,
	0xa0, 0x42, 0x43, 0xb4, 0xd9, 0x1b, 0x85, 0xcc, 0xba, 0x7d, 0xf0, 0x28, 0x87, 0xe9, 0xa3, 0x7a,
	0xe8, 0xcc, 0xb7, 0xc7, 0xa2, 0x9d, 0x62, 0x97, 0xce, 0x76, 0xcd, 0x9a,
};

// OpusMono10ms: 44 bytes
static const uint8 OpusMono10ms[] =
{
	0xf0, 0xb5, 0x0c, 0x89, 0x26, 0xc5, 0x9c, 0x6e, 0xdf, 0xaf, 0x9b, 0x42, 0x20, 0x3c, 0x4a, 0x45,
	0x8a, 0xe1, 0x9d, 0x8e, 0xd5, 0xce, 0x4d, 0xd4, 0x7a, 0xf7, 0xee, 0x9d, 0xf4, 0x7b, 0xdc, 0x84,
	0xc9, 0xbf, 0x0f, 0xcc, 0x8b, 0x40, 0x96, 0x4f, 0xbb, 0x75, 0xb5, 0x3d,
};

using FDecoderPtr = TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe>;
using FAudioOutputPtr = TSharedPtr<IElectraDecoderAudioOutput, ESPMode::ThreadSafe>;
using EChannelPosition = IElectraDecoderAudioOutput::EChannelPosition;

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

template <typename ValueType>
bool CheckEqual(FAutomationTestBase& InTest, const TCHAR* InWhat, const ValueType& InActual, const ValueType& InExpected)
{
	if constexpr (std::is_enum_v<ValueType> || std::is_integral_v<ValueType>)
	{
		return InTest.TestEqual(InWhat, static_cast<int64>(InActual), static_cast<int64>(InExpected));
	}
	else
	{
		return InTest.TestEqual(InWhat, InActual, InExpected);
	}
}

TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> FindFactory()
{
	IModularFeatures::FScopedLockModularFeatureList ScopedLock;
	TArray<IElectraCodecModularFeature*> Features = IModularFeatures::Get().GetModularFeatureImplementations<IElectraCodecModularFeature>(IElectraCodecFactoryModule::GetModularFeatureName());
	for (IElectraCodecModularFeature* Feature : Features)
	{
		TArray<TWeakPtr<IElectraCodecFactory, ESPMode::ThreadSafe>> Factories;
		Feature->GetListOfFactories(Factories);
		for (const TWeakPtr<IElectraCodecFactory, ESPMode::ThreadSafe>& WeakFactory : Factories)
		{
			TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = WeakFactory.Pin();
			if (Factory.IsValid() && Factory->GetProviderInformation().GetName() == TEXT("libOpus"))
			{
				return Factory;
			}
		}
	}
	return nullptr;
}

/** Builds an Opus specific box body (ISO/IEC 14496-12 encapsulation of Opus, section 4.3.2). All values are big endian. */
TArray<uint8> MakeDOps(uint8 InVersion, uint8 InChannels, uint16 InPreSkip, uint32 InSampleRate, uint8 InMappingFamily, uint8 InStreamCount = 0, uint8 InCoupledCount = 0, const TArray<uint8>& InMapping = TArray<uint8>())
{
	TArray<uint8> Box;
	Box.Add(InVersion);
	Box.Add(InChannels);
	Box.Add((uint8)(InPreSkip >> 8));
	Box.Add((uint8)(InPreSkip & 0xff));
	Box.Add((uint8)(InSampleRate >> 24));
	Box.Add((uint8)((InSampleRate >> 16) & 0xff));
	Box.Add((uint8)((InSampleRate >> 8) & 0xff));
	Box.Add((uint8)(InSampleRate & 0xff));
	Box.Add(0);
	Box.Add(0);
	Box.Add(InMappingFamily);
	if (InMappingFamily != 0)
	{
		Box.Add(InStreamCount);
		Box.Add(InCoupledCount);
		Box.Append(InMapping);
	}
	return Box;
}

Electra::FCodecTypeFormat MakeOpusFormat(const TArray<uint8>& InDOps, const TCHAR* InRFC6381 = TEXT("Opus"))
{
	Electra::FCodecTypeFormat Format;
	Format.Type = Electra::FCodecTypeFormat::EType::Audio;
	Format.RFC6381 = InRFC6381;
	Format.DCR = InDOps;
	Electra::FCodecTypeFormat::FAudio Audio;
	Audio.SampleRate = 48000;
	Format.Properties.Set<Electra::FCodecTypeFormat::FAudio>(Audio);
	return Format;
}

FDecoderPtr CreateDecoder(const Electra::FCodecTypeFormat& InFormat)
{
	TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = FindFactory();
	return Factory.IsValid() ? Factory->CreateDecoder(InFormat, TMap<FString, FVariant>()) : nullptr;
}

IElectraDecoder::FInputAccessUnit MakeAccessUnit(const uint8* InData, int32 InSize, int64 InPTSTicks = 0, uint64 InUserValue = 0)
{
	IElectraDecoder::FInputAccessUnit AccessUnit;
	AccessUnit.Data = InData;
	AccessUnit.DataSize = InSize;
	AccessUnit.PTS = FTimespan(InPTSTicks);
	AccessUnit.DTS = AccessUnit.PTS;
	AccessUnit.UserValue = InUserValue;
	AccessUnit.Flags = EElectraDecoderFlags::IsSyncSample;
	return AccessUnit;
}

/** Decodes one packet and returns its output, or null if decoding failed. */
FAudioOutputPtr DecodeOne(FAutomationTestBase& InTest, IElectraDecoder& InDecoder, const uint8* InData, int32 InSize, const TMap<FString, FVariant>& InOptions = TMap<FString, FVariant>())
{
	const IElectraDecoder::EDecoderError Result = InDecoder.DecodeAccessUnit(MakeAccessUnit(InData, InSize, 4000000, 77), InOptions);
	if (!CheckEqual(InTest, TEXT("Packet accepted"), Result, IElectraDecoder::EDecoderError::None))
	{
		return nullptr;
	}
	if (!CheckEqual(InTest, TEXT("Output available after one packet"), InDecoder.HaveOutput(), IElectraDecoder::EOutputStatus::Available))
	{
		return nullptr;
	}
	return StaticCastSharedPtr<IElectraDecoderAudioOutput>(InDecoder.GetOutput());
}

/** Checks the channel positions of an output against the expected list. */
void CheckPositions(FAutomationTestBase& InTest, const FAudioOutputPtr& InOutput, const TArray<EChannelPosition>& InExpected)
{
	if (!InTest.TestTrue(TEXT("Output is valid"), InOutput.IsValid()))
	{
		return;
	}
	CheckEqual(InTest, TEXT("Channel count"), InOutput->GetNumChannels(), InExpected.Num());
	for (int32 Index = 0; Index < InExpected.Num(); ++Index)
	{
		CheckEqual(InTest, *FString::Printf(TEXT("Position of channel %d"), Index), InOutput->GetChannelPosition(Index), InExpected[Index]);
	}
	CheckEqual(InTest, TEXT("Position past the last channel"), InOutput->GetChannelPosition(InExpected.Num()), EChannelPosition::Invalid);
}

// Self-delimited TOC-only packets (RFC 6716 Appendix B): every stream but the last carries a TOC byte and a zero length byte.
// A frame without data is decoded as concealment and gives 20 ms of output at 48 kHz.
static const uint8 TocOnlyFourStreams[] = { 0xf8, 0x00, 0xf8, 0x00, 0xf8, 0x00, 0xf8 };
static const uint8 TocOnlyThreeStreams[] = { 0xf8, 0x00, 0xf8, 0x00, 0xf8 };
static const uint8 TocOnlyOneStream[] = { 0xf8 };

}

using namespace OpusDecoderElectraTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOpusDecoderFactoryTest, "Media.ElectraCodecs.Contract.OpusDecoder.FactoryRegisteredAndSupportAnswers", OpusDecoderElectraTests::TestFlags)
bool FOpusDecoderFactoryTest::RunTest(const FString& Parameters)
{
	TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = FindFactory();
	if (!TestTrue(TEXT("libOpus factory is registered"), Factory.IsValid()))
	{
		return false;
	}
	CheckEqual(*this, TEXT("Version is the libopus version string"), Factory->GetProviderInformation().GetVersion(), FString(ANSI_TO_TCHAR(opus_get_version_string())));

	const TMap<FString, FVariant> NoOptions;
	TMap<FString, FVariant> Info;
	CheckEqual(*this, TEXT("Opus is supported"), Factory->SupportsDecoding(Info, MakeOpusFormat(TArray<uint8>()), NoOptions), 5);
	CheckEqual(*this, TEXT("A human readable name is supplied when the format has none"), ElectraDecodersUtil::GetVariantValueFString(Info, IElectraDecoderFormatInfo::HumanReadableFormatName), FString(TEXT("Opus")));
	Info.Empty();
	Electra::FCodecTypeFormat Named = MakeOpusFormat(TArray<uint8>(), TEXT("opus"));
	Named.HumanReadableFormatInfo = TEXT("Already named");
	CheckEqual(*this, TEXT("Codec string match ignores case"), Factory->SupportsDecoding(Info, Named, NoOptions), 5);
	TestFalse(TEXT("No name is supplied when the format already has one"), Info.Contains(IElectraDecoderFormatInfo::HumanReadableFormatName));
	CheckEqual(*this, TEXT("AAC is not supported"), Factory->SupportsDecoding(Info, MakeOpusFormat(TArray<uint8>(), TEXT("mp4a.40.2")), NoOptions), 0);
	CheckEqual(*this, TEXT("Opus prefix with more text is not supported"), Factory->SupportsDecoding(Info, MakeOpusFormat(TArray<uint8>(), TEXT("Opus2")), NoOptions), 0);

	Electra::FCodecTypeFormat Video;
	Video.Type = Electra::FCodecTypeFormat::EType::Video;
	Video.RFC6381 = TEXT("Opus");
	Video.Properties.Set<Electra::FCodecTypeFormat::FVideo>(Electra::FCodecTypeFormat::FVideo());
	CheckEqual(*this, TEXT("Video type is rejected"), Factory->SupportsDecoding(Info, Video, NoOptions), 0);
	TestNull(TEXT("No decoder for video properties"), Factory->CreateDecoder(Video, NoOptions).Get());

	FDecoderPtr Decoder = Factory->CreateDecoder(MakeOpusFormat(TArray<uint8>()), NoOptions);
	if (TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		CheckEqual(*this, TEXT("Type is audio"), Decoder->GetType(), IElectraDecoder::EType::Audio);
		TestTrue(TEXT("A bitstream processor is provided"), Decoder->CreateBitstreamProcessor().IsValid());
		Decoder->Close();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOpusDecoderStereoTest, "Media.ElectraCodecs.Contract.OpusDecoder.StereoPacketDecodesToInterleavedFloat", OpusDecoderElectraTests::TestFlags)
bool FOpusDecoderStereoTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeOpusFormat(MakeDOps(0, 2, 312, 48000, 0)));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	FAudioOutputPtr Output = DecodeOne(*this, *Decoder, OpusStereo20ms, UE_ARRAY_COUNT(OpusStereo20ms));
	if (Output.IsValid())
	{
		CheckEqual(*this, TEXT("20 ms at 48 kHz"), Output->GetNumFrames(), 960);
		CheckEqual(*this, TEXT("Sample rate"), Output->GetSampleRate(), 48000);
		TestTrue(TEXT("Interleaved"), Output->IsInterleaved());
		CheckEqual(*this, TEXT("Float samples"), Output->GetSampleFormat(), IElectraDecoderAudioOutput::ESampleFormat::Float);
		CheckEqual(*this, TEXT("Bytes per sample"), Output->GetBytesPerSample(), 4);
		CheckEqual(*this, TEXT("Bytes per frame"), Output->GetBytesPerFrame(), 8);
		CheckEqual(*this, TEXT("PTS"), Output->GetPTS().GetTicks(), (int64)4000000);
		CheckEqual(*this, TEXT("User value"), Output->GetUserValue(), (uint64)77);
		CheckPositions(*this, Output, { EChannelPosition::L, EChannelPosition::R });
		const float* Left = static_cast<const float*>(Output->GetData(0));
		const float* Right = static_cast<const float*>(Output->GetData(1));
		TestTrue(TEXT("Channel 1 starts one sample after channel 0"), Left != nullptr && Right == Left + 1);
		TestNull(TEXT("No data past the last channel"), Output->GetData(2));
		TestNull(TEXT("No data for a negative channel"), Output->GetData(-1));
		float Peak = 0.0f;
		for (int32 Index = 0; Left && Index < Output->GetNumFrames() * 2; ++Index)
		{
			Peak = FMath::Max(Peak, FMath::Abs(Left[Index]));
		}
		TestTrue(TEXT("Decoded tone is audible and not clipped"), Peak > 0.01f && Peak <= 1.0f);
	}
	CheckEqual(*this, TEXT("No more output"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOpusDecoderSampleRateTest, "Media.ElectraCodecs.Contract.OpusDecoder.OutputRateFollowsInputRate", OpusDecoderElectraTests::TestFlags)
bool FOpusDecoderSampleRateTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		uint32 InputRate;
		int32 ExpectedRate;
	};
	// Opus decodes at 8, 12, 16, 24 or 48 kHz; the decoder picks the smallest rate that is not below the input rate.
	const FCase Cases[] = { { 0, 48000 }, { 44100, 48000 }, { 24000, 24000 }, { 22050, 24000 }, { 16000, 16000 }, { 12000, 12000 }, { 11025, 12000 }, { 8000, 8000 } };
	for (const FCase& Case : Cases)
	{
		TMap<FString, FVariant> Options;
		Options.Emplace(TEXT("dOps"), FVariant(MakeDOps(0, 1, 0, Case.InputRate, 0)));
		FDecoderPtr Decoder = CreateDecoder(MakeOpusFormat(TArray<uint8>()));
		if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
		{
			return false;
		}
		FAudioOutputPtr Output = DecodeOne(*this, *Decoder, OpusMono10ms, UE_ARRAY_COUNT(OpusMono10ms), Options);
		if (Output.IsValid())
		{
			CheckEqual(*this, *FString::Printf(TEXT("Output rate for input rate %u"), Case.InputRate), Output->GetSampleRate(), Case.ExpectedRate);
			CheckEqual(*this, *FString::Printf(TEXT("10 ms of frames for input rate %u"), Case.InputRate), Output->GetNumFrames(), Case.ExpectedRate / 100);
			CheckPositions(*this, Output, { EChannelPosition::C });
		}
		Decoder->Close();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOpusDecoderSurroundTest, "Media.ElectraCodecs.Contract.OpusDecoder.MappingFamiliesSetChannelPositions", OpusDecoderElectraTests::TestFlags)
bool FOpusDecoderSurroundTest::RunTest(const FString& Parameters)
{
	{
		// 5.1 in Vorbis order: 2 coupled streams plus 2 mono streams.
		TMap<FString, FVariant> Options;
		Options.Emplace(TEXT("dcr"), FVariant(MakeDOps(0, 6, 0, 48000, 1, 4, 2, { 0, 4, 1, 2, 3, 5 })));
		FDecoderPtr Decoder = CreateDecoder(MakeOpusFormat(TArray<uint8>()));
		if (TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
		{
			FAudioOutputPtr Output = DecodeOne(*this, *Decoder, TocOnlyFourStreams, UE_ARRAY_COUNT(TocOnlyFourStreams), Options);
			CheckPositions(*this, Output, { EChannelPosition::L, EChannelPosition::C, EChannelPosition::R, EChannelPosition::Ls, EChannelPosition::Rs, EChannelPosition::LFE });
			if (Output.IsValid())
			{
				CheckEqual(*this, TEXT("Concealed 20 ms frame"), Output->GetNumFrames(), 960);
				CheckEqual(*this, TEXT("Bytes per frame for 6 channels"), Output->GetBytesPerFrame(), 24);
			}
			Decoder->Close();
		}
	}
	{
		// Discrete channels have no defined position and are numbered.
		TMap<FString, FVariant> Options;
		Options.Emplace(TEXT("dcr"), FVariant(MakeDOps(0, 3, 0, 48000, 255, 3, 0, { 0, 1, 2 })));
		FDecoderPtr Decoder = CreateDecoder(MakeOpusFormat(TArray<uint8>()));
		if (TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
		{
			FAudioOutputPtr Output = DecodeOne(*this, *Decoder, TocOnlyThreeStreams, UE_ARRAY_COUNT(TocOnlyThreeStreams), Options);
			CheckPositions(*this, Output, { EChannelPosition::Unspec0, EChannelPosition::Unspec1, EChannelPosition::Unspec2 });
			Decoder->Close();
		}
	}
	{
		// Family 1 with 3 channels is L, C, R.
		TMap<FString, FVariant> Options;
		Options.Emplace(TEXT("dcr"), FVariant(MakeDOps(0, 3, 0, 48000, 1, 2, 1, { 0, 2, 1 })));
		FDecoderPtr Decoder = CreateDecoder(MakeOpusFormat(TArray<uint8>()));
		if (TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
		{
			static const uint8 TwoStreams[] = { 0xf8, 0x00, 0xf8 };
			FAudioOutputPtr Output = DecodeOne(*this, *Decoder, TwoStreams, UE_ARRAY_COUNT(TwoStreams), Options);
			CheckPositions(*this, Output, { EChannelPosition::L, EChannelPosition::C, EChannelPosition::R });
			Decoder->Close();
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOpusDecoderBadConfigTest, "Media.ElectraCodecs.Contract.OpusDecoder.BadConfigurationFailsWithMessage", OpusDecoderElectraTests::TestFlags)
bool FOpusDecoderBadConfigTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		const TCHAR* Name;
		TArray<uint8> DOps;
		const TCHAR* ExpectedText;
	};
	TArray<uint8> Truncated = MakeDOps(0, 2, 0, 48000, 0);
	Truncated.SetNum(10);
	TArray<FCase> Cases;
	Cases.Add({ TEXT("Box shorter than 11 bytes"), Truncated, TEXT("Incomplete") });
	Cases.Add({ TEXT("Version 1"), MakeDOps(1, 2, 0, 48000, 0), TEXT("version") });
	Cases.Add({ TEXT("Ambisonics family 2"), MakeDOps(0, 4, 0, 48000, 2, 4, 0, { 0, 1, 2, 3 }), TEXT("Ambisonics") });
	Cases.Add({ TEXT("Reserved family 7"), MakeDOps(0, 2, 0, 48000, 7, 1, 1, { 0, 1 }), TEXT("mapping family") });
	Cases.Add({ TEXT("Family 1 mapping table cut short"), MakeDOps(0, 6, 0, 48000, 1, 4, 2, { 0, 4 }), TEXT("Incomplete") });
	Cases.Add({ TEXT("Family 0 with 3 channels"), MakeDOps(0, 3, 0, 48000, 0), TEXT("channels") });
	Cases.Add({ TEXT("Family 1 with 9 channels"), MakeDOps(0, 9, 0, 48000, 1, 9, 0, { 0, 1, 2, 3, 4, 5, 6, 7, 8 }), TEXT("channels") });
	Cases.Add({ TEXT("Family 1 with more coupled than total streams"), MakeDOps(0, 2, 0, 48000, 1, 1, 2, { 0, 1 }), TEXT("init") });
	for (const FCase& Case : Cases)
	{
		TMap<FString, FVariant> Options;
		Options.Emplace(TEXT("dcr"), FVariant(Case.DOps));
		FDecoderPtr Decoder = CreateDecoder(MakeOpusFormat(TArray<uint8>()));
		if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
		{
			return false;
		}
		CheckEqual(*this, *FString::Printf(TEXT("%s: packet is refused"), Case.Name), Decoder->DecodeAccessUnit(MakeAccessUnit(TocOnlyOneStream, UE_ARRAY_COUNT(TocOnlyOneStream)), Options), IElectraDecoder::EDecoderError::Error);
		const FString Message = Decoder->GetError().GetMessage();
		TestTrue(*FString::Printf(TEXT("%s: message '%s' names the problem"), Case.Name, *Message), Message.Contains(Case.ExpectedText));
		CheckEqual(*this, *FString::Printf(TEXT("%s: error state sticks"), Case.Name), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::Error);
		Decoder->Close();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOpusDecoderBadPacketTest, "Media.ElectraCodecs.Contract.OpusDecoder.InvalidPacketFailsWithError", OpusDecoderElectraTests::TestFlags)
bool FOpusDecoderBadPacketTest::RunTest(const FString& Parameters)
{
	// Code 3 packet announcing 48 frames of 20 ms: 960 ms is above the 120 ms limit of RFC 6716 section 3.2.5.
	static const uint8 TooLong[] = { 0xfb, 0x30, 0x00, 0x00 };
	FDecoderPtr Decoder = CreateDecoder(MakeOpusFormat(MakeDOps(0, 2, 0, 48000, 0)));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	CheckEqual(*this, TEXT("Over-long packet is refused"), Decoder->DecodeAccessUnit(MakeAccessUnit(TooLong, UE_ARRAY_COUNT(TooLong)), TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::Error);
	TestTrue(TEXT("Error is set"), Decoder->GetError().IsSet());
	CheckEqual(*this, TEXT("Library error code is kept"), (int32)Decoder->GetError().GetSdkCode(), (int32)OPUS_INVALID_PACKET);
	TestFalse(TEXT("No partial output is left"), Decoder->GetOutput().IsValid());
	CheckEqual(*this, TEXT("Error state sticks"), Decoder->DecodeAccessUnit(MakeAccessUnit(OpusStereo20ms, UE_ARRAY_COUNT(OpusStereo20ms)), TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::Error);
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOpusDecoderStateTest, "Media.ElectraCodecs.Contract.OpusDecoder.DrainNoBufferAndCloseStates", OpusDecoderElectraTests::TestFlags)
bool FOpusDecoderStateTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeOpusFormat(MakeDOps(0, 2, 0, 48000, 0)));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	const TMap<FString, FVariant> NoOptions;
	CheckEqual(*this, TEXT("Empty access unit is accepted"), Decoder->DecodeAccessUnit(MakeAccessUnit(nullptr, 0), NoOptions), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Empty access unit gives no output"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	CheckEqual(*this, TEXT("Packet accepted"), Decoder->DecodeAccessUnit(MakeAccessUnit(OpusStereo20ms, UE_ARRAY_COUNT(OpusStereo20ms)), NoOptions), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Second packet refused while output is pending"), Decoder->DecodeAccessUnit(MakeAccessUnit(OpusStereo20ms, UE_ARRAY_COUNT(OpusStereo20ms)), NoOptions), IElectraDecoder::EDecoderError::NoBuffer);
	CheckEqual(*this, TEXT("End of data"), Decoder->SendEndOfData(), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Second end of data while draining"), Decoder->SendEndOfData(), IElectraDecoder::EDecoderError::EndOfData);
	CheckEqual(*this, TEXT("Pending output comes before end of data"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::Available);
	TestTrue(TEXT("Output returned"), Decoder->GetOutput().IsValid());
	CheckEqual(*this, TEXT("Input while draining reports end of data"), Decoder->DecodeAccessUnit(MakeAccessUnit(OpusStereo20ms, UE_ARRAY_COUNT(OpusStereo20ms)), NoOptions), IElectraDecoder::EDecoderError::EndOfData);
	CheckEqual(*this, TEXT("End of data reported"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::EndOfData);
	CheckEqual(*this, TEXT("End of data reported only once"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	CheckEqual(*this, TEXT("Input accepted again after the drain"), Decoder->DecodeAccessUnit(MakeAccessUnit(OpusStereo20ms, UE_ARRAY_COUNT(OpusStereo20ms)), NoOptions), IElectraDecoder::EDecoderError::None);
	Decoder->Close();
	TestTrue(TEXT("Closed decoder reports an error"), Decoder->GetError().IsSet());
	CheckEqual(*this, TEXT("Decode after close"), Decoder->DecodeAccessUnit(MakeAccessUnit(OpusStereo20ms, UE_ARRAY_COUNT(OpusStereo20ms)), NoOptions), IElectraDecoder::EDecoderError::Error);
	CheckEqual(*this, TEXT("HaveOutput after close"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::Error);
	CheckEqual(*this, TEXT("End of data after close"), Decoder->SendEndOfData(), IElectraDecoder::EDecoderError::Error);
	CheckEqual(*this, TEXT("Flush after close"), Decoder->Flush(), IElectraDecoder::EDecoderError::Error);
	TestFalse(TEXT("Close dropped the pending output"), Decoder->GetOutput().IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOpusDecoderCompatibilityTest, "Media.ElectraCodecs.Contract.OpusDecoder.ConfigChangeCompatibility", OpusDecoderElectraTests::TestFlags)
bool FOpusDecoderCompatibilityTest::RunTest(const FString& Parameters)
{
	const TArray<uint8> Stereo = MakeDOps(0, 2, 312, 48000, 0);
	FDecoderPtr Unconfigured = CreateDecoder(MakeOpusFormat(TArray<uint8>()));
	FDecoderPtr Decoder = CreateDecoder(MakeOpusFormat(Stereo));
	if (!TestTrue(TEXT("Decoders created"), Unconfigured.IsValid() && Decoder.IsValid()))
	{
		return false;
	}
	TMap<FString, FVariant> Mono;
	Mono.Emplace(TEXT("dcr"), FVariant(MakeDOps(0, 1, 312, 48000, 0)));
	CheckEqual(*this, TEXT("Without a configuration any change is compatible"), Unconfigured->IsCompatibleWith(Mono), IElectraDecoder::ECSDCompatibility::Compatible);

	TMap<FString, FVariant> Same;
	Same.Emplace(TEXT("dcr"), FVariant(Stereo));
	CheckEqual(*this, TEXT("Identical configuration is compatible"), Decoder->IsCompatibleWith(Same), IElectraDecoder::ECSDCompatibility::Compatible);
	TMap<FString, FVariant> SameAsCsd;
	SameAsCsd.Emplace(TEXT("csd"), FVariant(Stereo));
	CheckEqual(*this, TEXT("Configuration under the csd key is used when dcr is absent"), Decoder->IsCompatibleWith(SameAsCsd), IElectraDecoder::ECSDCompatibility::Compatible);
	CheckEqual(*this, TEXT("Channel count change needs drain and reset"), Decoder->IsCompatibleWith(Mono), IElectraDecoder::ECSDCompatibility::DrainAndReset);
	TMap<FString, FVariant> OtherPreSkip;
	OtherPreSkip.Emplace(TEXT("dcr"), FVariant(MakeDOps(0, 2, 100, 48000, 0)));
	CheckEqual(*this, TEXT("Pre-skip change needs drain and reset"), Decoder->IsCompatibleWith(OtherPreSkip), IElectraDecoder::ECSDCompatibility::DrainAndReset);
	TMap<FString, FVariant> Broken;
	Broken.Emplace(TEXT("dcr"), FVariant(TArray<uint8>({ 0x00, 0x02 })));
	CheckEqual(*this, TEXT("Unparsable configuration needs drain and reset"), Decoder->IsCompatibleWith(Broken), IElectraDecoder::ECSDCompatibility::DrainAndReset);
	TestFalse(TEXT("Checking compatibility does not set an error"), Decoder->GetError().IsSet());

	TestTrue(TEXT("Reset succeeds"), Decoder->ResetToCleanStart());
	CheckEqual(*this, TEXT("After reset the decoder has no configuration"), Decoder->IsCompatibleWith(Mono), IElectraDecoder::ECSDCompatibility::Compatible);
	Unconfigured->Close();
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOpusDecoderMissingConfigTest, "Media.ElectraCodecs.Contract.OpusDecoder.MissingConfigurationSetsError", OpusDecoderElectraTests::TestFlags)
bool FOpusDecoderMissingConfigTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeOpusFormat(TArray<uint8>()));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	CheckEqual(*this, TEXT("Packet without any configuration is refused"), Decoder->DecodeAccessUnit(MakeAccessUnit(OpusStereo20ms, UE_ARRAY_COUNT(OpusStereo20ms)), TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::Error);
	TestTrue(TEXT("The refusal is reported through GetError"), Decoder->GetError().IsSet());
	CheckEqual(*this, TEXT("Decoder stays in the error state"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::Error);
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOpusDecoderFlushTest, "Media.ElectraCodecs.Contract.OpusDecoder.FlushKeepsCreationConfiguration", OpusDecoderElectraTests::TestFlags)
bool FOpusDecoderFlushTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeOpusFormat(MakeDOps(0, 2, 312, 48000, 0)));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("First packet decodes"), DecodeOne(*this, *Decoder, OpusStereo20ms, UE_ARRAY_COUNT(OpusStereo20ms)).IsValid());
	CheckEqual(*this, TEXT("Packet accepted"), Decoder->DecodeAccessUnit(MakeAccessUnit(OpusStereo20ms, UE_ARRAY_COUNT(OpusStereo20ms)), TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Flush succeeds"), Decoder->Flush(), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Flush discarded the pending output"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	CheckEqual(*this, TEXT("Packet after flush is accepted"), Decoder->DecodeAccessUnit(MakeAccessUnit(OpusStereo20ms, UE_ARRAY_COUNT(OpusStereo20ms)), TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Packet after flush gives output"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::Available);
	Decoder->Close();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
