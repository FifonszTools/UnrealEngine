// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && defined(ELECTRA_DECODERS_ENABLE_DX)

#include "aac/AAC_AudioDecoder_Windows.h"
#include "CodecTypeFormat.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "ElectraDecodersUtils.h"
#include "HAL/IConsoleManager.h"
#include "IElectraCodecFactory.h"
#include "IElectraDecoder.h"
#include "Misc/ScopeExit.h"
#include "Misc/Variant.h"
#include "Templates/SharedPointer.h"

/*
	Tests for the Windows (Media Foundation) AAC decoder factory: which stream formats it claims and which decoder it creates.
	The factory is created directly, because with a null RHI the platform module does not register it with the codec factory.
	No media is decoded.
*/
namespace AACAudioDecoderWindowsTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// Console variable of the ElectraDecoders module that skips the check whether the Media Foundation transform can be created.
	const TCHAR* const DoNotProbeTransformsCVarName = TEXT("ElectraDecoders.bDoNotProbeMFTransforms");

	Electra::FCodecTypeFormat MakeAACFormat(uint32 InObjectType, uint32 InAudioObjectType, uint32 InNumChannels, uint32 InChannelConfiguration)
	{
		Electra::FCodecTypeFormat Format;
		Format.Type = Electra::FCodecTypeFormat::EType::Audio;
		Format.FourCC = ElectraDecodersUtil::Make4CC('m', 'p', '4', 'a');
		Electra::FCodecTypeFormat::FAudio Audio;
		Audio.NumChannels = InNumChannels;
		Audio.ChannelConfiguration = InChannelConfiguration;
		Audio.SampleRate = 48000;
		Audio.SamplesPerBlock = 1024;
		Electra::FCodecTypeFormat::FAudio::FMPEGObjectType ObjectType;
		ObjectType.ObjectType = InObjectType;
		ObjectType.AudioObjectType = InAudioObjectType;
		Audio.ObjectType.Set<Electra::FCodecTypeFormat::FAudio::FMPEGObjectType>(ObjectType);
		Format.Properties.Set<Electra::FCodecTypeFormat::FAudio>(Audio);
		return Format;
	}

	// AAC-LC stereo, MPEG-4 audio (ObjectTypeIndication 0x40), audio object type 2.
	Electra::FCodecTypeFormat MakeAACLCStereo()
	{
		return MakeAACFormat(0x40, 2, 2, 2);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAACAudioDecoderWindowsSupportRulesTest, "Media.ElectraCodecs.Contract.AACDecoderWindows.SupportsOnlyMPEG4AACUpToSixChannels", AACAudioDecoderWindowsTests::TestFlags)
bool FAACAudioDecoderWindowsSupportRulesTest::RunTest(const FString& Parameters)
{
	using namespace AACAudioDecoderWindowsTests;
	using FAudio = Electra::FCodecTypeFormat::FAudio;

	TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = FAACAudioDecoderWindows::CreateFactory();
	if (!TestTrue(TEXT("CreateFactory returns a factory"), Factory.IsValid()))
	{
		return false;
	}

	// The availability of the Media Foundation transform depends on the host. Skip that probe so the format rules decide alone.
	IConsoleVariable* DoNotProbe = IConsoleManager::Get().FindConsoleVariable(DoNotProbeTransformsCVarName);
	if (!DoNotProbe)
	{
		AddError(TEXT("The test setup failed: no console variable ElectraDecoders.bDoNotProbeMFTransforms"));
		return false;
	}
	const bool bPreviousDoNotProbe = DoNotProbe->GetBool();
	DoNotProbe->Set(true, ECVF_SetByCode);
	ON_SCOPE_EXIT
	{
		DoNotProbe->Set(bPreviousDoNotProbe, ECVF_SetByCode);
	};

	TMap<FString, FVariant> Info;
	const TMap<FString, FVariant> NoOptions;
	auto Supports = [&Factory, &Info, &NoOptions](const Electra::FCodecTypeFormat& InFormat) -> int32
	{
		return Factory->SupportsDecoding(Info, InFormat, NoOptions);
	};

	// Audio object types the Media Foundation AAC decoder handles: LC (2), HE-AAC/SBR (5), HE-AACv2/PS (29).
	TestEqual(TEXT("AAC-LC stereo is supported"), Supports(MakeAACLCStereo()), 1);
	TestEqual(TEXT("HE-AAC (SBR, AOT 5) is supported"), Supports(MakeAACFormat(0x40, 5, 2, 2)), 1);
	TestEqual(TEXT("HE-AACv2 (PS, AOT 29) is supported"), Supports(MakeAACFormat(0x40, 29, 2, 2)), 1);
	TestEqual(TEXT("AAC Main (AOT 1) is not supported"), Supports(MakeAACFormat(0x40, 1, 2, 2)), 0);
	TestEqual(TEXT("AAC LTP (AOT 4) is not supported"), Supports(MakeAACFormat(0x40, 4, 2, 2)), 0);
	TestEqual(TEXT("USAC (AOT 42) is not supported"), Supports(MakeAACFormat(0x40, 42, 2, 2)), 0);
	TestEqual(TEXT("MPEG-1 audio object type indication (0x6B) is not supported"), Supports(MakeAACFormat(0x6B, 2, 2, 2)), 0);
	TestEqual(TEXT("MPEG-2 AAC LC object type indication (0x67) is not supported"), Supports(MakeAACFormat(0x67, 2, 2, 2)), 0);

	// Channel limits: at most 6 channels and channel configurations 1 to 6.
	TestEqual(TEXT("5.1 (6 channels, configuration 6) is supported"), Supports(MakeAACFormat(0x40, 2, 6, 6)), 1);
	TestEqual(TEXT("7 channels are not supported"), Supports(MakeAACFormat(0x40, 2, 7, 6)), 0);
	TestEqual(TEXT("Channel configuration 7 (7.1) is not supported"), Supports(MakeAACFormat(0x40, 2, 6, 7)), 0);
	TestEqual(TEXT("8 channels in configuration 0 are not supported"), Supports(MakeAACFormat(0x40, 2, 8, 0)), 0);

	// Without object type information only the FourCC and the channel limits decide.
	{
		Electra::FCodecTypeFormat NoObjectType = MakeAACLCStereo();
		NoObjectType.Properties.Get<FAudio>().ObjectType.Set<FEmptyVariantState>(FEmptyVariantState());
		TestEqual(TEXT("mp4a without object type information is supported"), Supports(NoObjectType), 1);
		NoObjectType.Properties.Get<FAudio>().NumChannels = 7;
		TestEqual(TEXT("mp4a without object type information and 7 channels is not supported"), Supports(NoObjectType), 0);
	}

	// Formats that are not AAC audio.
	{
		Electra::FCodecTypeFormat OtherFourCC = MakeAACLCStereo();
		OtherFourCC.FourCC = ElectraDecodersUtil::Make4CC('O', 'p', 'u', 's');
		TestEqual(TEXT("Opus FourCC is not supported"), Supports(OtherFourCC), 0);
		OtherFourCC.FourCC = ElectraDecodersUtil::Make4CC('a', 'c', '-', '3');
		TestEqual(TEXT("AC-3 FourCC is not supported"), Supports(OtherFourCC), 0);

		Electra::FCodecTypeFormat WrongType = MakeAACLCStereo();
		WrongType.Type = Electra::FCodecTypeFormat::EType::Video;
		TestEqual(TEXT("A format typed as video is not supported even with audio properties"), Supports(WrongType), 0);

		Electra::FCodecTypeFormat NoAudioProperties = MakeAACLCStereo();
		NoAudioProperties.Properties.Set<FEmptyVariantState>(FEmptyVariantState());
		TestEqual(TEXT("An audio format without audio properties is not supported"), Supports(NoAudioProperties), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAACAudioDecoderWindowsCreateDecoderTest, "Media.ElectraCodecs.Contract.AACDecoderWindows.CreatesAudioDecoderOnlyForAudioProperties", AACAudioDecoderWindowsTests::TestFlags)
bool FAACAudioDecoderWindowsCreateDecoderTest::RunTest(const FString& Parameters)
{
	using namespace AACAudioDecoderWindowsTests;

	TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = FAACAudioDecoderWindows::CreateFactory();
	if (!TestTrue(TEXT("CreateFactory returns a factory"), Factory.IsValid()))
	{
		return false;
	}
	const TMap<FString, FVariant> NoOptions;

	// Creating the decoder does not create the Media Foundation transform yet; that happens on the first decode.
	TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe> Decoder = Factory->CreateDecoder(MakeAACLCStereo(), NoOptions);
	if (TestTrue(TEXT("An AAC audio format creates a decoder"), Decoder.IsValid()))
	{
		TestTrue(TEXT("The created decoder is an audio decoder"), Decoder->GetType() == IElectraDecoder::EType::Audio);
		Decoder->Close();
		Decoder.Reset();
	}

	Electra::FCodecTypeFormat VideoProperties = MakeAACLCStereo();
	Electra::FCodecTypeFormat::FVideo Video;
	Video.Width = 64;
	Video.Height = 64;
	VideoProperties.Properties.Set<Electra::FCodecTypeFormat::FVideo>(Video);
	TestFalse(TEXT("A format with video properties creates no decoder"), Factory->CreateDecoder(VideoProperties, NoOptions).IsValid());

	Electra::FCodecTypeFormat NoProperties = MakeAACLCStereo();
	NoProperties.Properties.Set<FEmptyVariantState>(FEmptyVariantState());
	TestFalse(TEXT("A format without properties creates no decoder"), Factory->CreateDecoder(NoProperties, NoOptions).IsValid());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && ELECTRA_DECODERS_ENABLE_DX
